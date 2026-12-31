// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_replay.cpp — one process of several, replayed alone.
//
// A parent and a child run live, on one thread, and each records what its link's
// flushes applied. Then each graph is built again with nobody opposite, fed its
// records, and must give every output callback the same value in the same cycle.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "flywheel/dag.hpp"
#include "flywheel/dag_async.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_remote.hpp"
#include "flywheel/dag_replay.hpp"

namespace {

using dag::ComputeNode;
using dag::NodePtr;
using dag::async::Engine;
using dag::async::ReplayCoordinator;
using dag::async::ReplaySample;
using dag::remote::Bytes;
using dag::remote::ByteSpan;
using dag::remote::Endpoint;
using dag::remote::EndpointPtr;
using dag::remote::InProcessTransport;
using dag::remote::LinkPtr;
using dag::remote::LinkReplay;
using dag::remote::LinkStatus;

using TransportPtr = std::shared_ptr<InProcessTransport>;
using Log = std::vector<std::string>;
using Records = std::vector<LinkReplay::Record>;

/// The parent's graph, over whatever node stands for its own source, `knob`. It
/// reads a load and a queue of events from its peer, and sends it `enabled`.
/// Every output callback writes "cycle name=value" to the log.
struct ParentGraph {
    ParentGraph(Engine& engine, const TransportPtr& transport, const NodePtr& knob)
        : endpoint(Endpoint::make("parent", transport)) {
        link = endpoint->link("link");
        load = link->optionalInput<double>("load");
        events = link->queue<double>("event", 8);
        enable = engine.makeInput<bool>("enable", false);
        link->output<bool>("enabled", enable);
        total = ComputeNode<double, std::optional<double>, double>::make(
            "total", {load, knob}, [](const std::optional<double>& l, const double k) { return l.value_or(-1.0) + k; });
        engine.addOutput<double>(total, [this, &engine](const double v) {
            log.push_back(std::format("{} total={}", engine.cycleCount(), v));
        });
        engine.addOutput<std::vector<double>>(events, [this, &engine](const std::vector<double>& batch) {
            std::string text = std::format("{} events=", engine.cycleCount());
            for (const double e : batch) text += std::format("{},", e);
            log.push_back(std::move(text));
        });
        engine.addOutput<LinkStatus>(link->statusNode(), [this, &engine](const LinkStatus& s) {
            log.push_back(std::format("{} status={}/{}", engine.cycleCount(), static_cast<int>(s.state), s.attaches));
        });
    }

    EndpointPtr endpoint;
    LinkPtr link;
    dag::remote::RemoteInputPtr<std::optional<double>> load;
    dag::remote::RemoteQueuePtr<double> events;
    dag::InputPtr<bool> enable;
    NodePtr total;
    Log log;
};

/// The child's graph: it reads `enabled` and sends a load and each change of it.
struct ChildGraph {
    ChildGraph(Engine& engine, const TransportPtr& transport) : endpoint(Endpoint::make("child", transport)) {
        link = endpoint->link("link");
        enabled = link->input<bool>("enabled", false);
        base = engine.makeInput<double>("base", 10.0);
        load = ComputeNode<double, bool, double>::make(
            "load", {enabled, base}, [](const bool on, const double b) { return on ? b : 0.0; });
        link->output<double>("load", load);
        link->output<double>("event", load);
        engine.addOutput<double>(load, [this, &engine](const double v) {
            log.push_back(std::format("{} load={}", engine.cycleCount(), v));
        });
        engine.addOutput<LinkStatus>(link->statusNode(), [this, &engine](const LinkStatus& s) {
            log.push_back(std::format("{} status={}/{}", engine.cycleCount(), static_cast<int>(s.state), s.attaches));
        });
    }

    EndpointPtr endpoint;
    LinkPtr link;
    dag::remote::RemoteInputPtr<bool> enabled;
    dag::InputPtr<double> base;
    NodePtr load;
    Log log;
};

/// A live child: an engine, its graph, and the records of its link's flushes.
struct LiveChild {
    explicit LiveChild(const TransportPtr& transport) : graph(engine, transport) {
        graph.link->setTap([this](const ByteSpan record) {
            records.push_back({engine.cycleCount(), Bytes(record.begin(), record.end())});
        });
        engine.install(graph.endpoint);
    }
    Engine engine;
    ChildGraph graph;
    Records records;
};

/// A live run: a parent whose knob the test turns, and a child that comes, goes
/// and comes back. Everything the replays need is kept.
struct LiveRun {
    LiveRun() : parent(parentEngine, transport, knob) {
        parentEngine.addSource(knob);
        parent.link->setTap([this](const ByteSpan record) {
            parentRecords.push_back({parentEngine.cycleCount(), Bytes(record.begin(), record.end())});
        });
        parentEngine.install(parent.endpoint);

        parentEngine.step();                 // nobody there yet
        child = std::make_unique<LiveChild>(transport);
        rounds(3);
        turn(1.5);
        rounds(1);
        parent.enable->set(true);
        rounds(3);
        for (const double base : {11.0, 12.0, 13.0}) {   // three of the child's cycles to none of the parent's
            child->graph.base->set(base);
            child->engine.step();
            transport->pump();
        }
        rounds(2);
        firstChildLog = child->graph.log;
        firstChildRecords = child->records;
        firstChildCycles = child->engine.cycleCount();
        child.reset();                       // the child goes
        rounds(2);
        turn(2.5);
        rounds(2);
        child = std::make_unique<LiveChild>(transport);   // and another takes its place
        rounds(4);
    }

    void turn(const double value) {
        knobSamples.push_back({parentEngine.cycleCount() + 1, value});
        knob->post(value);
    }
    void rounds(const int n) {
        for (int i = 0; i < n; ++i) {
            transport->pump();
            parentEngine.step();
            transport->pump();
            if (child) child->engine.step();
            transport->pump();
        }
    }

    TransportPtr transport = InProcessTransport::make();
    Engine parentEngine;
    std::shared_ptr<dag::async::AsyncInput<double>> knob = dag::async::AsyncInput<double>::make("knob");
    ParentGraph parent;
    Records parentRecords;
    std::vector<ReplaySample<double>> knobSamples;
    std::unique_ptr<LiveChild> child;
    Log firstChildLog;
    Records firstChildRecords;
    std::uint64_t firstChildCycles = 0;
};

/// One group for each of the first `cycles` cycles.
std::vector<ReplayCoordinator::Group> everyCycle(const std::uint64_t cycles) {
    std::vector<ReplayCoordinator::Group> schedule;
    for (std::uint64_t seq = 1; seq <= cycles; ++seq) schedule.push_back({seq, static_cast<std::int64_t>(seq)});
    return schedule;
}

TEST(RemoteReplay, TheLiveRunDidWhatTheReplaysAreComparedAgainst) {
    const LiveRun live;
    // Absent; attached with a load of 0; the knob; enabled; a batch of three;
    // absent; the knob; attached again, to a child that starts enabled.
    const Log expected{
        "1 total=-1",   "1 events=",         "1 status=0/0",
        "3 total=0",    "3 events=0,",       "3 status=1/1",
        "5 total=1.5",
        "7 total=11.5", "7 events=10,",
        "9 total=14.5", "9 events=11,12,13,",
        "11 total=0.5", "11 status=0/1",
        "13 total=1.5",
        "16 total=12.5", "16 events=10,",    "16 status=1/2",
    };
    EXPECT_EQ(live.parent.log, expected);
    // One record for each cycle in which the link gave the graph something:
    // 3, 7, 9, 11 and 16. A flush that applied nothing recorded nothing.
    ASSERT_EQ(live.parentRecords.size(), 5u);
    std::vector<std::uint64_t> cycles;
    for (const LinkReplay::Record& record : live.parentRecords) cycles.push_back(record.seq);
    EXPECT_EQ(cycles, (std::vector<std::uint64_t>{3, 7, 9, 11, 16}));
    EXPECT_EQ(live.parentEngine.cycleCount(), 18u);
}

TEST(RemoteReplay, AParentReplayedAloneGivesEveryCallbackTheSameValueInTheSameCycle) {
    const LiveRun live;

    const TransportPtr nobody = InProcessTransport::make();
    Engine engine;
    const auto coordinator = ReplayCoordinator::make(everyCycle(live.parentEngine.cycleCount()));
    const auto knob = dag::async::ReplayInput<double>::make("knob", live.knobSamples, coordinator);
    ParentGraph replayed(engine, nobody, knob);
    engine.addSource(coordinator);
    engine.addSource(knob);
    engine.addSource(LinkReplay::make(replayed.link, live.parent.link->replaySignature(), live.parentRecords,
                                      coordinator));
    engine.install(replayed.endpoint);
    coordinator->setExhaustedCallback([&engine] { engine.stop(); });
    engine.run();   // the coordinator wakes it: no thread, no clock

    EXPECT_EQ(replayed.log, live.parent.log);
    EXPECT_EQ(replayed.link->status(), live.parent.link->status());
    EXPECT_EQ(replayed.load->current(), live.parent.load->current());
    EXPECT_EQ(nobody->pendingCount(), 0u);   // what it would send goes nowhere
}

TEST(RemoteReplay, AChildReplayedAloneGivesEveryCallbackTheSameValueInTheSameCycle) {
    const LiveRun live;
    ASSERT_FALSE(live.firstChildRecords.empty());

    const TransportPtr nobody = InProcessTransport::make();
    Engine engine;
    const auto coordinator = ReplayCoordinator::make(everyCycle(live.firstChildCycles));
    ChildGraph replayed(engine, nobody);
    engine.addSource(coordinator);
    engine.addSource(LinkReplay::make(replayed.link, replayed.link->replaySignature(), live.firstChildRecords,
                                      coordinator));
    engine.install(replayed.endpoint);
    // The child's own input moved in three of its cycles: replayed as the test's own source would be.
    const std::vector<std::pair<std::uint64_t, double>> bases{{8, 11.0}, {9, 12.0}, {10, 13.0}};
    for (std::uint64_t cycle = 1; cycle <= live.firstChildCycles; ++cycle) {
        for (const auto& [at, base] : bases)
            if (at == cycle) replayed.base->set(base);
        engine.step();
    }
    EXPECT_EQ(replayed.log, live.firstChildLog);
}

TEST(RemoteReplay, ARecordHoldsTheStatusAndWhatMoved) {
    const TransportPtr transport = InProcessTransport::make();
    Engine a;
    Engine b;
    const auto endpointA = Endpoint::make("a", transport);
    const auto endpointB = Endpoint::make("b", transport);
    const auto linkA = endpointA->link("ab");
    const auto linkB = endpointB->link("ab");
    const auto level = linkA->input<double>("level", 0.0);
    const auto other = linkA->input<double>("other", 0.0);
    const auto source = b.makeInput<double>("source", 1.0);
    const auto steady = b.makeInput<double>("steady", 7.0);
    linkB->output<double>("level", source);
    linkB->output<double>("other", steady);
    std::vector<Bytes> records;
    linkA->setTap([&records](const ByteSpan record) { records.emplace_back(record.begin(), record.end()); });
    a.install(endpointA);
    b.install(endpointB);
    const auto round = [&] {
        transport->pump();
        b.step();
        transport->pump();
        a.step();
    };
    for (int i = 0; i < 3; ++i) round();
    ASSERT_EQ(records.size(), 1u);   // the attach, with both values
    source->set(5.0);
    round();
    round();
    ASSERT_EQ(records.size(), 2u);
    // Attached, once; one edge, the first import, holding a value: 5.0.
    Bytes expected;
    dag::remote::WireWriter out(expected);
    out.u8(1);
    out.u64(1);
    out.u32(1);
    out.u32(0);
    out.u8(1);
    dag::remote::encode(out, 5.0);
    EXPECT_EQ(records[1], expected);

    transport->sever("ab");
    round();
    ASSERT_EQ(records.size(), 3u);
    // Absent, attached once so far; both inputs to their absent values.
    Bytes down;
    dag::remote::WireWriter downOut(down);
    downOut.u8(0);
    downOut.u64(1);
    downOut.u32(2);
    downOut.u32(0);
    downOut.u8(0);
    downOut.u32(1);
    downOut.u8(0);
    EXPECT_EQ(records[2], down);
    EXPECT_EQ(linkA->replaySignature(), "level:f64:input;other:f64:input");
    EXPECT_EQ(level->current(), 0.0);
    EXPECT_EQ(other->current(), 0.0);
}

TEST(RemoteReplay, RecordsFromALinkThatImportedOtherwiseAreRefused) {
    const TransportPtr nobody = InProcessTransport::make();
    const auto endpoint = Endpoint::make("e", nobody);
    const auto link = endpoint->link("l");
    link->input<double>("level", 0.0);
    link->queue<double>("events", 4);
    const auto coordinator = ReplayCoordinator::make({});
    EXPECT_NO_THROW(LinkReplay::make(link, "level:f64:input;events:f64:queue", {}, coordinator));
    try {
        LinkReplay::make(link, "level:f32:input", {}, coordinator);
        FAIL() << "took records from another graph";
    } catch (const std::invalid_argument& e) {
        EXPECT_STREQ(e.what(), "dag::remote: link 'l': these records were taken from a link that imported "
                               "'level:f32:input', and this one imports 'level:f64:input;events:f64:queue'");
    }
    EXPECT_THROW(LinkReplay::make(nullptr, "", {}, coordinator), std::invalid_argument);
    EXPECT_THROW(LinkReplay::make(link, link->replaySignature(), {}, nullptr), std::invalid_argument);
}

TEST(RemoteReplay, ARecordTheLinkCannotReadThrowsNamingTheLink) {
    const TransportPtr nobody = InProcessTransport::make();
    const auto endpoint = Endpoint::make("e", nobody);
    const auto link = endpoint->link("l");
    link->input<double>("level", 0.0);
    const auto message = [&](const Bytes& record) -> std::string {
        try {
            link->replay(record);
        } catch (const dag::remote::WireError& e) {
            return e.what();
        }
        return "no WireError";
    };
    EXPECT_EQ(message(Bytes{}), "dag::remote: link 'l': a replay record is cut short: 1 bytes wanted, 0 left");
    EXPECT_EQ(message(Bytes{std::byte{3}}),
              "dag::remote: link 'l': a replay record holds 3 where a link's state is 0, 1 or 2");
    Bytes wrongEdge;
    dag::remote::WireWriter out(wrongEdge);
    out.u8(1);
    out.u64(1);
    out.u32(1);
    out.u32(4);
    out.u8(0);
    EXPECT_EQ(message(wrongEdge), "dag::remote: link 'l': a replay record names import 4 of 1");
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
