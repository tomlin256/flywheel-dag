// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_engines.cpp — engines wired to each other: a parent that reads a
// value from each of several children and drives an input on each.
//
// Every engine is stepped by the test and the transport is pumped by the test,
// on one thread, so each test says which cycle of which engine sees what.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "flywheel/dag.hpp"
#include "flywheel/dag_async.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_remote.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_timeseries.hpp"
#include "log_capture.hpp"

namespace {

using dag::ComputeNode;
using dag::async::Engine;
using dag::remote::Endpoint;
using dag::remote::EndpointPtr;
using dag::remote::InProcessTransport;
using dag::remote::LinkPtr;
using dag::remote::LinkState;
using dag::remote::LinkStatus;
using dag::remote::Overflow;

using TransportPtr = std::shared_ptr<InProcessTransport>;

constexpr std::size_t kChildren = 3;

std::string childName(const std::size_t i) { return "child-" + std::to_string(i + 1); }

/// A child: it reads `enabled` from its parent and reports a load, which is its
/// base load while enabled and 0 otherwise. It also publishes each change of its
/// load as an event.
struct Child {
    Child(const TransportPtr& transport, const std::string& name, const double baseLoad)
        : endpoint(Endpoint::make(name, transport)) {
        link = endpoint->link(name);
        enabled = link->input<bool>("enabled", false);
        base = engine.makeInput<double>(name + ".base", baseLoad);
        load = ComputeNode<double, bool, double>::make(
            name + ".load", {enabled, base}, [](const bool on, const double b) { return on ? b : 0.0; });
        link->output<double>("load", load);
        link->output<double>("event", load);
        engine.install(endpoint);
        engine.addOutput<bool>(enabled, [this](const bool on) { seen.emplace_back(engine.cycleCount(), on); });
    }

    Engine engine;
    EndpointPtr endpoint;
    LinkPtr link;
    dag::remote::RemoteInputPtr<bool> enabled;
    dag::InputPtr<double> base;
    dag::NodePtr load;
    std::vector<std::pair<std::uint64_t, bool>> seen;   // each value of enabled, with its cycle
};

/// A parent with a slot for each of three children: it sets `enabled` on each,
/// reads each one's load, and sums the loads of the children that are attached.
struct Parent {
    explicit Parent(const TransportPtr& transport, const std::size_t eventBound = 8)
        : endpoint(Endpoint::make("parent", transport)) {
        for (std::size_t i = 0; i < kChildren; ++i) {
            const LinkPtr link = endpoint->link(childName(i));
            enable[i] = engine.makeInput<bool>("enable-" + std::to_string(i + 1), false);
            link->output<bool>("enabled", enable[i]);
            load[i] = link->optionalInput<double>("load");
            events[i] = link->queue<double>("event", eventBound);
            links[i] = link;
        }
        total = ComputeNode<double, std::optional<double>, std::optional<double>, std::optional<double>>::make(
            "total", {load[0], load[1], load[2]},
            [](const std::optional<double>& a, const std::optional<double>& b, const std::optional<double>& c) {
                return a.value_or(0.0) + b.value_or(0.0) + c.value_or(0.0);
            });
        engine.install(endpoint);
        engine.addOutput<double>(total, [this](const double v) { totals.emplace_back(engine.cycleCount(), v); });
        for (std::size_t i = 0; i < kChildren; ++i)
            engine.addOutput<std::vector<double>>(events[i], [this, i](const std::vector<double>& batch) {
                for (const double e : batch) eventsSeen[i].push_back(e);
            });
    }

    Engine engine;
    EndpointPtr endpoint;
    std::array<LinkPtr, kChildren> links;
    std::array<dag::InputPtr<bool>, kChildren> enable;
    std::array<dag::remote::RemoteInputPtr<std::optional<double>>, kChildren> load;
    std::array<dag::remote::RemoteQueuePtr<double>, kChildren> events;
    dag::NodePtr total;
    std::vector<std::pair<std::uint64_t, double>> totals;
    std::array<std::vector<double>, kChildren> eventsSeen;
};


/// A parent and its children on one transport, with the rounds a test drives them by.
struct Family {
    Family() : parent(transport) {
        for (std::size_t i = 0; i < kChildren; ++i) join(i);
        settle();
    }

    /// Child i starts: a new engine, with the next base load of its slot.
    void join(const std::size_t i) {
        children[i] = std::make_unique<Child>(transport, childName(i), 10.0 * static_cast<double>(i + 1));
    }
    /// Child i stops: its engine and its end of the link are gone.
    void leave(const std::size_t i) { children[i].reset(); }

    /// One cycle of the parent, then one of each child, with everything sent delivered between.
    void round() {
        transport->pump();
        parent.engine.step();
        transport->pump();
        for (auto& child : children)
            if (child) child->engine.step();
        transport->pump();
    }
    void settle() {
        for (int i = 0; i < 4; ++i) round();
    }

    TransportPtr transport = InProcessTransport::make();
    Parent parent;
    std::array<std::unique_ptr<Child>, kChildren> children;
};

using Loads = std::array<std::optional<double>, kChildren>;

Loads loadsOf(const Parent& parent) {
    return {parent.load[0]->current(), parent.load[1]->current(), parent.load[2]->current()};
}

TEST(RemoteEngines, AParentReadsEachChildAndDrivesEach) {
    Family family;
    for (const LinkPtr& link : family.parent.links) EXPECT_EQ(link->status(), (LinkStatus{LinkState::Attached, 1}));
    for (const auto& child : family.children) EXPECT_TRUE(child->link->status().attached());
    EXPECT_EQ(loadsOf(family.parent), (Loads{0.0, 0.0, 0.0}));   // attached, and nobody enabled

    family.parent.enable[1]->set(true);
    family.settle();
    EXPECT_EQ(loadsOf(family.parent), (Loads{0.0, 20.0, 0.0}));
    EXPECT_FALSE(family.children[0]->enabled->current());
    EXPECT_TRUE(family.children[1]->enabled->current());

    family.parent.enable[0]->set(true);
    family.parent.enable[2]->set(true);
    family.settle();
    EXPECT_EQ(loadsOf(family.parent), (Loads{10.0, 20.0, 30.0}));
    EXPECT_EQ(family.parent.totals.back().second, 60.0);

    family.children[2]->base->set(35.0);   // a child's own change reaches the parent
    family.settle();
    EXPECT_EQ(family.parent.totals.back().second, 65.0);
}

TEST(RemoteEngines, ALoopThroughTwoEnginesIsOneCycleOfEach) {
    Family family;
    Child& child = *family.children[0];
    const std::uint64_t parentCycle = family.parent.engine.cycleCount();
    const std::uint64_t childCycle = child.engine.cycleCount();

    // Set between cycles: the parent's next cycle publishes it.
    family.parent.enable[0]->set(true);
    family.parent.engine.step();
    family.transport->pump();
    EXPECT_FALSE(child.enabled->current());   // across the boundary: not before the child cycles
    child.engine.step();
    EXPECT_EQ(child.seen.back(), (std::pair<std::uint64_t, bool>{childCycle + 1, true}));
    // The child's same cycle computed its load and sent it.
    family.transport->pump();
    EXPECT_EQ(family.parent.load[0]->current(), 0.0);   // not before the parent cycles
    family.parent.engine.step();
    EXPECT_EQ(family.parent.totals.back(), (std::pair<std::uint64_t, double>{parentCycle + 2, 10.0}));
}

TEST(RemoteEngines, AChildGoesAndComesBackWhileTheOthersRun) {
    Family family;
    for (const auto& enable : family.parent.enable) enable->set(true);
    family.settle();
    ASSERT_EQ(family.parent.totals.back().second, 60.0);

    family.leave(1);
    family.settle();
    EXPECT_EQ(family.parent.links[1]->status(), (LinkStatus{LinkState::Absent, 1}));
    EXPECT_EQ(loadsOf(family.parent), (Loads{10.0, std::nullopt, 30.0}));
    EXPECT_EQ(family.parent.totals.back().second, 40.0);

    family.children[0]->base->set(11.0);   // the others go on
    family.settle();
    EXPECT_EQ(family.parent.totals.back().second, 41.0);

    family.join(1);   // a new process in the slot: it starts from the parent's current state
    family.settle();
    EXPECT_EQ(family.parent.links[1]->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_TRUE(family.children[1]->enabled->current());
    EXPECT_EQ(loadsOf(family.parent), (Loads{11.0, 20.0, 30.0}));
    EXPECT_EQ(family.parent.links[0]->status().attaches, 1u);
}

TEST(RemoteEngines, AParentStartsWithNoChildren) {
    const TransportPtr transport = InProcessTransport::make();
    Parent parent(transport);
    parent.engine.step();
    transport->pump();
    parent.engine.step();
    EXPECT_EQ(loadsOf(parent), (Loads{std::nullopt, std::nullopt, std::nullopt}));
    for (const LinkPtr& link : parent.links) EXPECT_EQ(link->status(), (LinkStatus{LinkState::Absent, 0}));
    ASSERT_EQ(parent.totals.size(), 1u);
    EXPECT_EQ(parent.totals[0].second, 0.0);
}

TEST(RemoteEngines, AQueueDeliversEveryValueAChildPublishedInOrder) {
    Family family;
    family.parent.enable[0]->set(true);
    family.settle();
    for (const double base : {11.0, 12.0, 13.0}) {
        family.children[0]->base->set(base);
        family.children[0]->engine.step();   // three cycles of the child to none of the parent
        family.transport->pump();
    }
    family.settle();
    // From the child's first cycle on, which came after the attach: its load before it was enabled, too.
    EXPECT_EQ(family.parent.eventsSeen[0], (std::vector<double>{0.0, 10.0, 11.0, 12.0, 13.0}));
    EXPECT_EQ(family.parent.load[0]->current(), 13.0);
    EXPECT_EQ(family.parent.events[0]->droppedCount(), 0u);
}

TEST(RemoteEngines, AQueueThatFillsWhileTheParentDoesNotCycleCountsWhatItDrops) {
    const TransportPtr transport = InProcessTransport::make();
    Parent parent(transport, 2);
    Child child(transport, childName(0), 10.0);
    const auto round = [&] {
        transport->pump();
        parent.engine.step();
        transport->pump();
        child.engine.step();
        transport->pump();
    };
    parent.enable[0]->set(true);
    for (int i = 0; i < 4; ++i) round();
    parent.eventsSeen[0].clear();
    for (const double base : {11.0, 12.0, 13.0, 14.0}) {
        child.base->set(base);
        child.engine.step();
        transport->pump();
    }
    round();
    EXPECT_EQ(parent.eventsSeen[0], (std::vector<double>{13.0, 14.0}));
    EXPECT_EQ(parent.events[0]->droppedCount(), 2u);
}

TEST(RemoteEngines, EndsThatDoNotMatchBothShowRefusedAndEachSaysWhy) {
    const LogCapture log;
    const TransportPtr transport = InProcessTransport::make();
    Engine a;
    Engine b;
    const auto endpointA = Endpoint::make("a", transport);
    const auto endpointB = Endpoint::make("b", transport);
    const auto linkA = endpointA->link("ab");
    const auto linkB = endpointB->link("ab");
    const auto level = linkA->input<double>("level", 0.0);
    const auto text = b.makeInput<std::string>("text", "x");
    linkB->output<std::string>("level", text);
    a.install(endpointA);
    b.install(endpointB);
    for (int i = 0; i < 3; ++i) {
        transport->pump();
        a.step();
        transport->pump();
        b.step();
    }
    EXPECT_EQ(linkA->status(), (LinkStatus{LinkState::Refused, 0}));
    EXPECT_EQ(linkB->status(), (LinkStatus{LinkState::Refused, 0}));
    EXPECT_EQ(linkA->refusal(), "this end imports 'level' as f64 and the peer exports it as str");
    EXPECT_EQ(linkB->refusal(), "the peer imports 'level' as f64 and this end exports it as str");
    EXPECT_EQ(log.count(LogCapture::Level::warn), 2u);
    EXPECT_EQ(level->current(), 0.0);
}

TEST(RemoteEngines, AnImmediateTransportNeedsNoPump) {
    const TransportPtr transport = InProcessTransport::make(InProcessTransport::Delivery::Immediate);
    Parent parent(transport);
    Child child(transport, childName(0), 10.0);
    parent.enable[0]->set(true);
    for (int i = 0; i < 4; ++i) {
        parent.engine.step();
        child.engine.step();
    }
    EXPECT_TRUE(child.enabled->current());
    EXPECT_EQ(parent.load[0]->current(), 10.0);
    EXPECT_TRUE(parent.links[0]->status().attached());
}

TEST(RemoteEngines, ALinkIsReleasedWithItsEngine) {
    const TransportPtr transport = InProcessTransport::make();
    std::weak_ptr<dag::remote::Link> parentLink;
    std::weak_ptr<dag::remote::Link> childLink;
    std::weak_ptr<dag::INode> frameNode;
    {
        Parent parent(transport);
        Child child(transport, childName(0), 10.0);
        for (int i = 0; i < 3; ++i) {
            transport->pump();
            parent.engine.step();
            transport->pump();
            child.engine.step();
        }
        ASSERT_TRUE(parent.links[0]->status().attached());
        parentLink = parent.links[0];
        childLink = child.link;
        frameNode = std::const_pointer_cast<dag::INode>(child.engine.outputNodes()[0]);
    }
    // No sanitizer on every host finds a cycle of shared_ptrs: the test does.
    EXPECT_TRUE(parentLink.expired());
    EXPECT_TRUE(childLink.expired());
    EXPECT_TRUE(frameNode.expired());
    EXPECT_EQ(transport->pump(), 0u);
}

// ── Two threads ──────────────────────────────────────────────────────────────
//
// Every other test here steps its engines from one thread. This one runs each
// engine on a thread of its own, over a transport that delivers on the sender's
// thread, which is how two engines share a process. Nothing waits on a clock:
// each value is sent in answer to the one before, and each engine stops itself
// at the last.

TEST(RemoteEngines, TwoEnginesThatRunOnTwoThreadsPassAValueBackAndForth) {
    constexpr int kLast = 500;
    const TransportPtr transport = InProcessTransport::make(InProcessTransport::Delivery::Immediate);

    // near sends `ping`; far answers with the same number; near sends the next.
    Engine near;
    const auto nearEnd = Endpoint::make("near", transport);
    const auto nearLink = nearEnd->link("ab");
    const auto ping = dag::async::AsyncInput<int>::make("ping", 0);
    near.addSource(ping);
    nearLink->output<int>("ping", ping);
    const auto pong = nearLink->input<int>("pong", -1);
    std::vector<int> answers;
    near.addOutput<int>(pong, [&](const int value) {
        if (value < 0) return;   // nobody there yet, or the far end before a ping reached it
        answers.push_back(value);
        if (value == kLast) near.stop();
        else ping->post(value + 1);
    });
    near.install(nearEnd);

    Engine far;
    const auto farEnd = Endpoint::make("far", transport);
    const auto farLink = farEnd->link("ab");
    const auto heard = farLink->input<int>("ping", -1);
    const auto answer = ComputeNode<int, int>::make("answer", {heard}, [](const int value) { return value; });
    farLink->output<int>("pong", answer);
    far.addOutput<int>(answer, [&](const int value) {
        if (value == kLast) far.stop();   // after this cycle, which sends the last answer
    });
    far.install(farEnd);

    std::thread nearThread([&near] { near.run(); });
    std::thread farThread([&far] { far.run(); });
    nearThread.join();
    farThread.join();

    // Each ping was sent in answer to the one before, so none was skipped.
    ASSERT_EQ(answers.size(), static_cast<std::size_t>(kLast) + 1);
    for (int i = 0; i <= kLast; ++i) ASSERT_EQ(answers[static_cast<std::size_t>(i)], i);
    EXPECT_TRUE(nearLink->status().attached());
    EXPECT_TRUE(farLink->status().attached());
}

// ── A restored child ─────────────────────────────────────────────────────────

/// A child that sums the levels its parent sends, in a stateful node.
struct SummingChild {
    SummingChild(const TransportPtr& transport, const std::shared_ptr<dag::IStateStore>& store)
        : endpoint(Endpoint::make("child", transport)) {
        link = endpoint->link("link");
        level = link->optionalInput<double>("level");
        present = ComputeNode<double, std::optional<double>>::make(
            "present", {level}, [](const std::optional<double>& v) { return v.value_or(0.0); });
        sum = dag::ts::RollingSumNode::make("sum", present, 8);
        engine.install(endpoint);
        engine.addOutput<double>(sum, [this](const double v) { delivered.push_back(v); });
        engine.setStateStore(store);
    }

    Engine engine;
    EndpointPtr endpoint;
    LinkPtr link;
    dag::remote::RemoteInputPtr<std::optional<double>> level;
    dag::NodePtr present;
    std::shared_ptr<dag::ts::RollingSumNode> sum;
    std::vector<double> delivered;
};

TEST(RemoteEngines, ARestoredChildReadsItsParentsCurrentValueAtTheAttach) {
    const TransportPtr transport = InProcessTransport::make();
    const auto store = std::make_shared<dag::InMemoryStateStore>();
    Engine parent;
    const auto endpoint = Endpoint::make("parent", transport);
    const auto link = endpoint->link("link");
    const auto level = parent.makeInput<double>("level", 1.0);
    link->output<double>("level", level);
    parent.install(endpoint);

    auto child = std::make_unique<SummingChild>(transport, store);
    const auto round = [&] {
        transport->pump();
        parent.step();
        transport->pump();
        child->engine.step();
        transport->pump();
    };
    for (int i = 0; i < 3; ++i) round();
    level->set(2.0);
    round();
    level->set(3.0);
    round();
    // The parent's first frame was there before the child's first cycle: it took 1, 2 and 3.
    EXPECT_EQ(child->sum->filled(), 3u);
    EXPECT_EQ(child->delivered.back(), 6.0);
    child->engine.saveState();

    child.reset();
    level->set(4.0);   // the parent moves on while the child is away
    parent.step();
    transport->pump();

    child = std::make_unique<SummingChild>(transport, store);
    ASSERT_TRUE(child->engine.restoreState());
    child->engine.step();
    EXPECT_EQ(child->sum->filled(), 3u);   // absent is not a sample to a restored node
    for (int i = 0; i < 3; ++i) round();
    // One more sample: the value the parent holds now, from the first frame.
    EXPECT_EQ(child->sum->filled(), 4u);
    EXPECT_EQ(child->delivered.back(), 10.0);
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
