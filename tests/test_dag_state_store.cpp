// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#include <gtest/gtest.h>

#include "flywheel/dag.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_timeseries.hpp"
#include "log_capture.hpp"
#include "stateful_node_rows.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace dag;
using namespace dag::ts;

// ─────────────────────────────────────────────────────────────────────────────
// Helper: feed N values into a node through an Input<double>
// ─────────────────────────────────────────────────────────────────────────────
template<typename Node>
static void feed(const std::shared_ptr<Input<double>>& inp,
                 const std::shared_ptr<Node>& node,
                 const std::vector<double>& values)
{
    EvalContext ctx;
    for (double v : values) { inp->set(v); node->eval(ctx); }
}

// ─────────────────────────────────────────────────────────────────────────────
// INodeState — basic value read/write
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, WriteReadDouble) {
    InMemoryStateStore store;
    // detail::MapNodeState is not part of the interface. Check double semantics
    // through an EWMANode's save/restore round-trip.
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EvalContext ctx;
    inp->set(10.0); ewma->eval(ctx);
    inp->set(20.0); ewma->eval(ctx);

    store.save({ewma});
    EXPECT_TRUE(store.hasSavedState());

    auto inp2  = Input<double>::make("x2", 0.0);
    auto ewma2 = EWMANode::make("ewma", inp2, 0.5);
    store.restore({ewma2});

    // Both ewma and ewma2 should now produce the same output on the same input
    inp->set(15.0);  ewma->eval(ctx);
    inp2->set(15.0); ewma2->eval(ctx);
    double v1 = get_value<double>(ewma->eval(ctx));
    double v2 = get_value<double>(ewma2->eval(ctx));
    EXPECT_NEAR(v1, v2, 1e-9);
}

TEST(NodeStateTests, WriteReadBool) {
    InMemoryStateStore store;
    EvalContext ctx;
    // Use AlwaysChangedPolicy so identical bool values still propagate dirty
    auto always = std::make_shared<AlwaysChangedPolicy>();
    auto boolInp = Input<bool>::make("bi", false, always);
    auto dbn2    = DebounceCountNode::make("dbn", boolInp, 3);
    boolInp->set(true); dbn2->eval(ctx);  // count=1
    boolInp->set(true); dbn2->eval(ctx);  // count=2

    store.save({dbn2});

    auto boolInp3 = Input<bool>::make("bi3", false, always);
    auto dbn3     = DebounceCountNode::make("dbn", boolInp3, 3);
    store.restore({dbn3});

    // dbn3 should have count=2; one more true → fires
    boolInp3->set(true); dbn3->eval(ctx);
    EXPECT_TRUE(get_value<bool>(dbn3->eval(ctx)));
}

TEST(NodeStateTests, WriteReadVecDouble) {
    InMemoryStateStore store;
    auto inp   = Input<double>::make("x", 0.0);
    auto delay = DelayNode<double>::make("d", inp, 3);
    EvalContext ctx;
    inp->set(1.0); delay->eval(ctx);
    inp->set(2.0); delay->eval(ctx);
    inp->set(3.0); delay->eval(ctx);

    store.save({delay});

    auto inp2   = Input<double>::make("x2", 0.0);
    auto delay2 = DelayNode<double>::make("d", inp2, 3);
    store.restore({delay2});

    // After restore, next input should emit the first buffered value
    inp->set(4.0);  delay->eval(ctx);
    inp2->set(4.0); delay2->eval(ctx);
    double v1 = get_value<double>(delay->eval(ctx));
    double v2 = get_value<double>(delay2->eval(ctx));
    EXPECT_NEAR(v1, v2, 1e-9);
}

TEST(NodeStateTests, SubBagIsolation) {
    // Write key "x" in parent and key "x" in sub("child") — no cross-contamination
    InMemoryStateStore store;
    auto inp  = Input<double>::make("raw", 0.0);
    auto gate = OutlierGateNode::make("gate", inp, 5, 3.0);

    EvalContext ctx;
    for (double v : {10.0, 11.0, 10.5, 9.8, 10.2, 10.0, 10.1}) {
        inp->set(v); gate->eval(ctx);
    }

    store.save({gate});
    EXPECT_TRUE(store.hasSavedState());

    auto inp2  = Input<double>::make("raw2", 0.0);
    auto gate2 = OutlierGateNode::make("gate", inp2, 5, 3.0);
    store.restore({gate2});

    // Subsequent outputs should match after restore
    for (double v : {10.3, 10.0}) {
        inp->set(v);  gate->eval(ctx);
        inp2->set(v); gate2->eval(ctx);
    }
    double v1 = get_value<double>(gate->eval(ctx));
    double v2 = get_value<double>(gate2->eval(ctx));
    EXPECT_NEAR(v1, v2, 1e-6);
}

TEST(NodeStateTests, SubBagNested) {
    // OutlierGateNode: sub("zscore") → sub("stats") — two-level nesting
    InMemoryStateStore store;
    auto inp  = Input<double>::make("raw", 0.0);
    auto gate = OutlierGateNode::make("gate", inp, 10, 3.0);

    EvalContext ctx;
    for (int i = 0; i < 15; ++i) { inp->set(10.0 + i * 0.1); gate->eval(ctx); }

    store.save({gate});

    auto inp2  = Input<double>::make("raw2", 0.0);
    auto gate2 = OutlierGateNode::make("gate", inp2, 10, 3.0);
    store.restore({gate2});

    inp->set(11.5);  gate->eval(ctx);
    inp2->set(11.5); gate2->eval(ctx);
    double v1 = get_value<double>(gate->eval(ctx));
    double v2 = get_value<double>(gate2->eval(ctx));
    EXPECT_NEAR(v1, v2, 1e-6);
}

TEST(NodeStateTests, MissingKeyThrows) {
    InMemoryStateStore store;
    store.save({});  // empty save — store has state but no nodes
    // Calling restore on an EWMANode whose state was never saved
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma_missing", inp, 0.5);
    // restore() should warn and skip (not throw) for missing nodes
    EXPECT_NO_THROW(store.restore({ewma}));
}

TEST(NodeStateTests, RestoreBeforeSaveReturnsFalse) {
    InMemoryStateStore store;
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    bool result = store.restore({ewma});
    EXPECT_FALSE(result);
}

namespace {
class BagProbe : public NodeBase, public IStatefulNode {
public:
    static auto make() { return std::shared_ptr<BagProbe>(new BagProbe); }
    std::string name() const override { return "probe"; }
    NodeKind kind() const override { return NodeKind::Input; }
    std::vector<NodePtr> inputs() const override { return {}; }
    ValuePtr eval(EvalContext&) override { throw std::logic_error("unexpected eval"); }
    void saveState(INodeState& s) const override {
        s["number"] = 1.;
        s["boolean"] = false;
        s["count"] = std::size_t{};
        s["vector"] = std::vector<double>{};
        s["unassigned"];
        s.sub("child");
    }
    void restoreState(const INodeState& s) override {
        for (auto k : {"number", "boolean", "count", "vector"}) {
            EXPECT_TRUE(s.contains(k)) << k;
        }
        EXPECT_FALSE(s.contains("missing"));
        EXPECT_FALSE(s.contains("unassigned"));
        EXPECT_TRUE(s.holdsEveryKey());
        EXPECT_TRUE(s.sub("child").holdsEveryKey());
    }
private:
    BagProbe() = default;
};
}

TEST(NodeStateTests, ContainsSaysWhetherTheBagHoldsAValue) {
    auto node = BagProbe::make();
    InMemoryStateStore store;
    store.save({node});
    EXPECT_TRUE(store.restore({node}));
}

// ─────────────────────────────────────────────────────────────────────────────
// EWMANode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, EWMASaveRestore) {
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.1);
    EvalContext ctx;
    feed(inp, ewma, {100, 105, 103, 107, 102});

    InMemoryStateStore store;
    store.save({ewma});

    auto inp2  = Input<double>::make("x", 0.0);
    auto ewma2 = EWMANode::make("ewma", inp2, 0.1);
    store.restore({ewma2});

    // Next tick must match
    inp->set(110.0);  ewma->eval(ctx);
    inp2->set(110.0); ewma2->eval(ctx);
    EXPECT_NEAR(get_value<double>(ewma->eval(ctx)),
                get_value<double>(ewma2->eval(ctx)), 1e-9);
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingStats save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, RollingStatsSaveRestore) {
    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 5);
    EvalContext ctx;
    feed(inp, stats, {10, 11, 12, 13, 14});  // full window

    InMemoryStateStore store;
    store.save({stats});

    auto inp2   = Input<double>::make("x", 0.0);
    auto stats2 = RollingStats::make("stats", inp2, 5);
    store.restore({stats2});

    // Push one more value — incremental result must match
    inp->set(15.0);  stats->eval(ctx);
    inp2->set(15.0); stats2->eval(ctx);
    EXPECT_NEAR(stats->mean(),   stats2->mean(),   1e-9);
    EXPECT_NEAR(stats->stddev(), stats2->stddev(), 1e-9);
}

// A restored RollingStats rebuilds the saved front and back split, and continues
// the original to the bit both before and after the window turns over.
TEST(NodeStateTests, RollingStatsRestoredContinuesTheOriginal) {
    // Distinct samples in [0, 1): the fractional parts of k·(√5 − 1)/2.
    const auto sample = [](int k) { return std::fmod(k * 0.6180339887498949, 1.0); };
    for (const int savedAfter : {40, 1000}) {
        auto inp   = Input<double>::make("x", 0.0);
        auto stats = RollingStats::make("stats", inp, 64);
        EvalContext ctx;
        for (int k = 1; k <= savedAfter; ++k) { inp->set(sample(k)); stats->eval(ctx); }

        InMemoryStateStore store;
        store.save({stats});
        auto inp2   = Input<double>::make("x", 0.0);
        auto stats2 = RollingStats::make("stats", inp2, 64);
        ASSERT_TRUE(store.restore({stats2}));

        for (int k = savedAfter + 1; k <= savedAfter + 1000; ++k) {
            inp->set(sample(k));  stats->eval(ctx);
            inp2->set(sample(k)); stats2->eval(ctx);
            ASSERT_EQ(stats2->mean(),   stats->mean())   << "saved after " << savedAfter << ", push " << k;
            ASSERT_EQ(stats2->stddev(), stats->stddev()) << "saved after " << savedAfter << ", push " << k;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingSumNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

namespace {

/// splitmix64, a fully specified generator: every platform draws the same samples.
std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t x = (state += 0x9e3779b97f4a7c15ULL);
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/// A sample drawn uniformly from [0, 1), every bit of its significand drawn.
double uniform01(std::uint64_t& state) {
    return static_cast<double>(splitmix64(state) >> 11) * 0x1.0p-53;
}

std::shared_ptr<Input<double>> alwaysFiringInput() {
    return Input<double>::make("x", 0.0, std::make_shared<AlwaysChangedPolicy>());
}

}  // namespace

// A restored RollingSumNode splits its window into the front and back the one
// saved held, so the two agree to the bit from there on. Saved before the first
// flip (after 40 pushes), with the front part used (after 1,000) and with the
// front just run out (after 1,024). The samples are drawn to every bit, so that
// their sums round, and a restore that split the window elsewhere would differ.
TEST(NodeStateTests, RollingSumRestoredContinuesTheOriginal) {
    constexpr std::size_t kWindow = 64;
    for (const int savedAfter : {40, 1000, 1024}) {
        std::uint64_t rng = 7;
        auto inp = alwaysFiringInput();
        auto sum = RollingSumNode::make("sum", inp, kWindow);
        EvalContext ctx;
        for (int k = 1; k <= savedAfter; ++k) { inp->set(uniform01(rng)); sum->eval(ctx); }

        InMemoryStateStore store;
        store.save({sum});
        auto inp2 = alwaysFiringInput();
        auto sum2 = RollingSumNode::make("sum", inp2, kWindow);
        ASSERT_TRUE(store.restore({sum2}));
        ASSERT_EQ(sum2->sum(), sum->sum()) << "saved after " << savedAfter;

        EvalContext ctx2;
        for (int k = savedAfter + 1; k <= savedAfter + 1000; ++k) {
            const double x = uniform01(rng);
            inp->set(x);  sum->eval(ctx);
            inp2->set(x); sum2->eval(ctx2);
            ASSERT_EQ(sum2->sum(), sum->sum()) << "saved after " << savedAfter << ", push " << k;
        }
    }
}

// Restore the node alone before the store gets a chance to put it back.
template<typename Node>
static void expectRefusedAlone(const Node& saved, Node& target) {
    dag::detail::MapNodeState bag("node '" + target.name() + "'");
    saved.saveState(bag);
    EXPECT_THROW(target.restoreState(bag), std::runtime_error);
}

// Alone and through a store, a snapshot wider than the window is refused before
// the restore changes anything: std::runtime_error, naming the node, the snapshot's length
// and the window. The node goes on from the samples it held.
TEST(NodeStateTests, RollingSumRefusesASnapshotOfALargerWindow) {
    for (const std::size_t savedWindow : {std::size_t{5}, std::size_t{8}}) {
        auto inp  = alwaysFiringInput();
        auto wide = RollingSumNode::make("rolling.sum", inp, savedWindow);
        EvalContext ctx;
        for (int k = 1; k <= 20; ++k) { inp->set(static_cast<double>(k)); wide->eval(ctx); }
        InMemoryStateStore store;
        store.save({wide});

        auto inp2   = alwaysFiringInput();
        auto narrow = RollingSumNode::make("rolling.sum", inp2, 4);
        EvalContext ctx2;
        for (const double x : {1.0, 2.0, 3.0}) { inp2->set(x); narrow->eval(ctx2); }
        expectRefusedAlone(*wide, *narrow);
        try {
            store.restore({narrow});
            ADD_FAILURE() << "restored a snapshot of " << savedWindow << " samples into a window of 4";
        } catch (const std::runtime_error& e) {
            const std::string msg = e.what();
            EXPECT_TRUE(msg.starts_with("RollingSumNode 'rolling.sum': ")) << "actual: " << msg;
            EXPECT_NE(msg.find(std::to_string(savedWindow) + " samples"), std::string::npos)
                << "actual: " << msg;
            EXPECT_NE(msg.find("window of 4"), std::string::npos) << "actual: " << msg;
        }
        EXPECT_EQ(narrow->sum(), 6.0) << "a snapshot of " << savedWindow;
        EXPECT_EQ(narrow->filled(), 3u) << "a snapshot of " << savedWindow;
        for (const double x : {4.0, 5.0}) { inp2->set(x); narrow->eval(ctx2); }
        EXPECT_EQ(narrow->sum(), 2.0 + 3.0 + 4.0 + 5.0) << "a snapshot of " << savedWindow;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// DeltaNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, DeltaNodeSaveRestore) {
    auto inp   = Input<double>::make("x", 0.0);
    auto delta = DeltaNode<double>::make("delta", inp);
    EvalContext ctx;
    feed(inp, delta, {10.0, 15.0, 12.0});

    InMemoryStateStore store;
    store.save({delta});

    auto inp2   = Input<double>::make("x", 0.0);
    auto delta2 = DeltaNode<double>::make("delta", inp2);
    store.restore({delta2});

    // Next input should give correct delta, not zero
    inp->set(20.0);  delta->eval(ctx);
    inp2->set(20.0); delta2->eval(ctx);
    EXPECT_NEAR(get_value<double>(delta->eval(ctx)),
                get_value<double>(delta2->eval(ctx)), 1e-9);
    EXPECT_NEAR(get_value<double>(delta2->eval(ctx)), 8.0, 1e-9);  // 20 - 12
}

// ─────────────────────────────────────────────────────────────────────────────
// DelayNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, DelayNodeSaveRestore) {
    auto inp   = Input<double>::make("x", 0.0);
    auto delay = DelayNode<double>::make("delay", inp, 3);
    EvalContext ctx;
    feed(inp, delay, {1.0, 2.0, 3.0, 4.0});  // warm after tick 4

    InMemoryStateStore store;
    store.save({delay});

    auto inp2   = Input<double>::make("x", 0.0);
    auto delay2 = DelayNode<double>::make("delay", inp2, 3);
    store.restore({delay2});

    EXPECT_TRUE(delay2->isWarm());

    inp->set(5.0);  delay->eval(ctx);
    inp2->set(5.0); delay2->eval(ctx);
    EXPECT_NEAR(get_value<double>(delay->eval(ctx)),
                get_value<double>(delay2->eval(ctx)), 1e-9);
}

// ─────────────────────────────────────────────────────────────────────────────
// Delay restore after a size change
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, DelayNodeRestoresWarmOnlyWithAFullBuffer) {
    struct Case { std::size_t before, count, after; };
    for (const Case c : {Case{4,20,8}, {7,20,8}, {0,20,8}, {4,20,4},
                         {4,4,4}, {4,3,4}, {8,4,4}, {8,3,4}}) {
        SCOPED_TRACE(::testing::Message() << c.before << " -> " << c.after << " after " << c.count);
        auto in = Input<double>::make("x", 0.0);
        auto saved = DelayNode<double>::make("delay", in, c.before, -1.0);
        EvalContext ctx;
        for (std::size_t k = 1; k <= c.count; ++k) {
            in->set(static_cast<double>(k));
            saved->eval(ctx);
        }
        InMemoryStateStore store;
        store.save({saved});
        auto restored = DelayNode<double>::make("delay", in, c.after, -1.0);
        ASSERT_TRUE(store.restore({restored}));
        const auto held = std::min(c.count, c.before);
        EXPECT_EQ(restored->bufferedCount(), held);
        EXPECT_EQ(restored->isWarm(), held == c.after && c.count > c.before);
        EXPECT_EQ(restored->filled(), restored->isWarm() ? c.after + 1 : held);
        const auto status = restored->windowStatusNode();
        for (std::size_t i = 1; i <= 12; ++i) {
            in->set(static_cast<double>(c.count + i));
            const bool warm = held + i > c.after;
            EXPECT_EQ(get_value<double>(restored->eval(ctx)), warm ? static_cast<double>(c.count + i - c.after) : -1.0);
            EXPECT_EQ(restored->isWarm(), warm);
            EXPECT_EQ(get_value<WindowStatus>(status->eval(ctx)).full(), warm);
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingMinMaxNode save/restore — verify entry tick preservation
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, RollingMinMaxFillsOnFromASnapshotOfASmallerWindow) {
    using Range = std::pair<double, double>;
    for (const std::size_t window : {4u, 0u}) {
        auto in = Input<double>::make("x", 0.0);
        auto saved = RollingMinMaxNode::make("mm", in, window);
        EvalContext ctx;
        for (int k = 1; k <= 20; ++k) { in->set(k); saved->eval(ctx); }
        InMemoryStateStore store;
        store.save({saved});
        auto restored = RollingMinMaxNode::make("mm", in, 8);
        ASSERT_TRUE(store.restore({restored}));
        const auto held = std::max(window, std::size_t{1});
        EXPECT_EQ(restored->filled(), held);
        for (std::size_t i = 1; i <= 12; ++i) {
            const auto newest = static_cast<double>(20 + i);
            in->set(newest);
            const auto count = std::min(held + i, std::size_t{8});
            EXPECT_EQ(get_value<Range>(restored->eval(ctx)), (Range{newest + 1 - static_cast<double>(count), newest}));
            EXPECT_EQ(restored->filled(), count);
        }
    }
}

TEST(NodeStateTests, AGateOnFilledOrIsWarmWaitsForARestoredNode) {
    using Range = std::pair<double, double>;
    using Result = std::optional<double>;
    auto in = Input<double>::make("x", 0.0);
    auto small = RollingMinMaxNode::make("mm", in, 4);
    auto shortDelay = DelayNode<double>::make("delay", in, 4, -1.0);
    EvalContext ctx;
    for (int k = 1; k <= 20; ++k) { in->set(k); small->eval(ctx); shortDelay->eval(ctx); }
    InMemoryStateStore store;
    store.save({small, shortDelay});
    auto mm = RollingMinMaxNode::make("mm", in, 8);
    auto delay = DelayNode<double>::make("delay", in, 8, -1.0);
    ASSERT_TRUE(store.restore({mm, delay}));
    auto minGate = ComputeNode<Result, Range, WindowStatus>::make("minGate", {mm, mm->windowStatusNode()},
        [](const Range& r, const WindowStatus& s) { return s.full() ? Result{r.first} : std::nullopt; });
    auto delayGate = ComputeNode<Result, double>::make("delayGate", {delay},
        [delay](double x) { return delay->isWarm() ? Result{x} : std::nullopt; });
    for (int k = 21; k <= 28; ++k) {
        in->set(k);
        EXPECT_EQ(get_value<Result>(minGate->eval(ctx)), k >= 24 ? Result{k - 7.0} : std::nullopt);
        EXPECT_EQ(get_value<Result>(delayGate->eval(ctx)), k >= 25 ? Result{k - 8.0} : std::nullopt);
    }
}

TEST(NodeStateTests, RollingMinMaxSaveRestore) {
    auto inp    = Input<double>::make("x", 0.0);
    auto minmax = RollingMinMaxNode::make("mm", inp, 3);
    EvalContext ctx;
    feed(inp, minmax, {10.0, 5.0, 8.0});

    InMemoryStateStore store;
    store.save({minmax});

    auto inp2    = Input<double>::make("x", 0.0);
    auto minmax2 = RollingMinMaxNode::make("mm", inp2, 3);
    store.restore({minmax2});

    inp->set(7.0);  minmax->eval(ctx);
    inp2->set(7.0); minmax2->eval(ctx);
    auto p1 = get_value<std::pair<double,double>>(minmax->eval(ctx));
    auto p2 = get_value<std::pair<double,double>>(minmax2->eval(ctx));
    EXPECT_NEAR(p1.first,  p2.first,  1e-9);  // min
    EXPECT_NEAR(p1.second, p2.second, 1e-9);  // max
}

TEST(NodeStateTests, RollingMinMaxEntryTickPreserved) {
    // Entries expire at the right tick after a restore.
    auto inp    = Input<double>::make("x", 0.0);
    auto minmax = RollingMinMaxNode::make("mm", inp, 3);
    EvalContext ctx;
    feed(inp, minmax, {1.0, 100.0, 2.0});

    InMemoryStateStore store;
    store.save({minmax});

    auto inp2    = Input<double>::make("x", 0.0);
    auto minmax2 = RollingMinMaxNode::make("mm", inp2, 3);
    store.restore({minmax2});

    // The fourth push, at tick 3 with a window of 3, evicts idx 0 (val=1.0).
    inp->set(3.0);  minmax->eval(ctx);
    inp2->set(3.0); minmax2->eval(ctx);

    auto p1 = get_value<std::pair<double,double>>(minmax->eval(ctx));
    auto p2 = get_value<std::pair<double,double>>(minmax2->eval(ctx));
    EXPECT_NEAR(p1.first,  p2.first,  1e-9);
    EXPECT_NEAR(p1.second, p2.second, 1e-9);
}

// ─────────────────────────────────────────────────────────────────────────────
// DebounceCountNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, DebounceCountSaveRestore) {
    // AlwaysChangedPolicy: setting the same bool value still propagates dirty
    auto always = std::make_shared<AlwaysChangedPolicy>();
    auto inp = Input<bool>::make("b", false, always);
    auto dbn = DebounceCountNode::make("dbn", inp, 3);
    EvalContext ctx;
    inp->set(true); dbn->eval(ctx);  // count=1
    inp->set(true); dbn->eval(ctx);  // count=2, not yet fired

    InMemoryStateStore store;
    store.save({dbn});

    auto inp2 = Input<bool>::make("b", false, always);
    auto dbn2 = DebounceCountNode::make("dbn", inp2, 3);
    store.restore({dbn2});

    // One more true → fires (count becomes 3)
    inp2->set(true); dbn2->eval(ctx);
    EXPECT_TRUE(get_value<bool>(dbn2->eval(ctx)));

    // False → resets
    inp2->set(false); dbn2->eval(ctx);
    EXPECT_FALSE(get_value<bool>(dbn2->eval(ctx)));
}

// ─────────────────────────────────────────────────────────────────────────────
// RateLimiterNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, RateLimiterSaveRestore) {
    auto inp = Input<double>::make("x", 0.0);
    auto rl  = RateLimiterNode<double>::make("rl", inp, 5.0);
    EvalContext ctx;
    inp->set(10.0); rl->eval(ctx);  // lastEmitted=10, hasEmitted=true

    InMemoryStateStore store;
    store.save({rl});

    auto inp2 = Input<double>::make("x", 0.0);
    auto rl2  = RateLimiterNode<double>::make("rl", inp2, 5.0);
    store.restore({rl2});

    // Input below threshold → no emit (cached stays at 10)
    inp2->set(12.0); rl2->eval(ctx);
    EXPECT_NEAR(get_value<double>(rl2->eval(ctx)), 10.0, 1e-9);

    // Input above threshold → emits
    inp2->set(16.0); rl2->eval(ctx);
    EXPECT_NEAR(get_value<double>(rl2->eval(ctx)), 16.0, 1e-9);
}

// ─────────────────────────────────────────────────────────────────────────────
// OutlierGateNode save/restore — tests delegation chain
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, OutlierGateSaveRestore) {
    auto inp  = Input<double>::make("raw", 0.0);
    auto gate = OutlierGateNode::make("gate", inp, 5, 2.5);
    EvalContext ctx;
    feed(inp, gate, {10.0, 10.1, 10.2, 9.9, 10.0});  // warm window

    InMemoryStateStore store;
    store.save({gate});

    auto inp2  = Input<double>::make("raw", 0.0);
    auto gate2 = OutlierGateNode::make("gate", inp2, 5, 2.5);
    store.restore({gate2});

    // Both nodes should produce same output on same input
    for (double v : {10.3, 100.0, 10.1}) {
        inp->set(v);  gate->eval(ctx);
        inp2->set(v); gate2->eval(ctx);
        EXPECT_NEAR(get_value<double>(gate->eval(ctx)),
                    get_value<double>(gate2->eval(ctx)), 1e-6)
            << "mismatch at v=" << v;
    }
}

TEST(NodeStateTests, OutlierGateDelegationChain) {
    // Verify the sub-bag nesting: gate → sub("zscore") → sub("stats")
    auto inp  = Input<double>::make("raw", 0.0);
    auto gate = OutlierGateNode::make("gate", inp, 8, 3.0);
    EvalContext ctx;
    for (int i = 0; i < 10; ++i) { inp->set(10.0 + i * 0.05); gate->eval(ctx); }

    InMemoryStateStore store;
    store.save({gate});

    auto inp2  = Input<double>::make("raw", 0.0);
    auto gate2 = OutlierGateNode::make("gate", inp2, 8, 3.0);
    store.restore({gate2});

    // Spike — both should detect and substitute the same mean
    inp->set(500.0);  gate->eval(ctx);
    inp2->set(500.0); gate2->eval(ctx);
    EXPECT_TRUE(gate->lastWasOutlier());
    EXPECT_TRUE(gate2->lastWasOutlier());
    EXPECT_NEAR(get_value<double>(gate->eval(ctx)),
                get_value<double>(gate2->eval(ctx)), 1e-6);
}

// ─────────────────────────────────────────────────────────────────────────────
// ThresholdNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, ThresholdNodeSaveRestore) {
    auto inp  = Input<double>::make("x", 0.0);
    auto thr  = ThresholdNode<double>::make(
        "thr", inp, 5.0, ThresholdNode<double>::Direction::Above, 1.0);
    EvalContext ctx;
    // Trigger the threshold
    inp->set(6.0); thr->eval(ctx);
    EXPECT_TRUE(get_value<bool>(thr->eval(ctx)));

    InMemoryStateStore store;
    store.save({thr});

    auto inp2 = Input<double>::make("x", 0.0);
    auto thr2 = ThresholdNode<double>::make(
        "thr", inp2, 5.0, ThresholdNode<double>::Direction::Above, 1.0);
    store.restore({thr2});

    // Value drops below level but not below hysteresis (5 - 1 = 4); stays true
    inp2->set(4.5); thr2->eval(ctx);
    EXPECT_TRUE(get_value<bool>(thr2->eval(ctx)));

    // Value drops below hysteresis threshold → false
    inp2->set(3.5); thr2->eval(ctx);
    EXPECT_FALSE(get_value<bool>(thr2->eval(ctx)));
}

// ─────────────────────────────────────────────────────────────────────────────
// A chain of restored nodes continues from the next sample
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, RestoredChainContinuesAtTheNextSample) {
    auto inp   = Input<double>::make("x", 0.0);
    auto ewma  = EWMANode::make("ewma", inp, 0.5);
    auto delta = DeltaNode<double>::make("delta", ewma);

    EvalContext ctx;
    feed(inp, delta, {10.0, 20.0, 30.0});

    InMemoryStateStore store;
    store.save({ewma, delta});

    auto inp2   = Input<double>::make("x", 0.0);
    auto ewma2  = EWMANode::make("ewma", inp2, 0.5);
    auto delta2 = DeltaNode<double>::make("delta", ewma2);

    store.restore({ewma2, delta2});

    // Both branches take the next value, starting from the same state.
    inp->set(40.0);  delta->eval(ctx);
    inp2->set(40.0); delta2->eval(ctx);
    EXPECT_NEAR(get_value<double>(delta->eval(ctx)),
                get_value<double>(delta2->eval(ctx)), 1e-9);
}

// ─────────────────────────────────────────────────────────────────────────────
// InMemoryStateStore — save/restore round-trip
// ─────────────────────────────────────────────────────────────────────────────

TEST(InMemoryStoreTests, SaveRestoreRoundTrip) {
    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 5);
    feed(inp, stats, {1, 2, 3, 4, 5});

    InMemoryStateStore store;
    EXPECT_FALSE(store.hasSavedState());
    store.save({stats});
    EXPECT_TRUE(store.hasSavedState());

    auto inp2   = Input<double>::make("x", 0.0);
    auto stats2 = RollingStats::make("stats", inp2, 5);
    EXPECT_TRUE(store.restore({stats2}));

    EXPECT_NEAR(stats->mean(),   stats2->mean(),   1e-9);
    EXPECT_NEAR(stats->stddev(), stats2->stddev(), 1e-9);
}

TEST(InMemoryStoreTests, RestoreBeforeSave) {
    InMemoryStateStore store;
    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 5);
    EXPECT_FALSE(store.restore({stats}));
}

TEST(InMemoryStoreTests, Reset) {
    InMemoryStateStore store;
    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 5);
    feed(inp, stats, {1, 2, 3});
    store.save({stats});
    EXPECT_TRUE(store.hasSavedState());
    store.reset();
    EXPECT_FALSE(store.hasSavedState());
    EXPECT_FALSE(store.restore({stats}));
}

namespace {

class LevelNode : public NodeBase, public IStatefulNode {
public:
    static auto make(std::string name, double level) {
        return std::shared_ptr<LevelNode>(new LevelNode(std::move(name), level));
    }

    std::string name() const override { return name_; }
    NodeKind kind() const override { return NodeKind::Input; }
    std::vector<NodePtr> inputs() const override { return {}; }
    ValuePtr eval(EvalContext&) override {
        markClean();
        return make_value(level);
    }
    void saveState(INodeState& s) const override {
        s["level"] = level;
        if (saveCount) s["count"] = count_;
    }
    void restoreState(const INodeState& s) override {
        if (++restores_ == refuseAt) {
            if (refusal) std::rethrow_exception(refusal);
            throw std::runtime_error(std::format("LevelNode '{}' refuses restore {}", name_, restores_));
        }
        level = s["level"].as<double>();
        count_ = s["count"].as<std::size_t>();
        markDirty();
    }
    void publishRestored() override {
        if (refusePublish) throw std::runtime_error("LevelNode '" + name_ + "' refuses to publish");
    }

    double level;
    bool saveCount = true;
    int refuseAt = 0;
    std::exception_ptr refusal;
    bool refusePublish = false;

private:
    LevelNode(std::string name, double value) : level(value), name_(std::move(name)) {}
    std::string name_;
    std::size_t count_ = 1;
    int restores_ = 0;
};

auto withoutCount(const std::string& name, double level) {
    auto node = LevelNode::make(name, level);
    node->saveCount = false;
    return node;
}

template<typename Run>
void expectPlainError(Run run, const std::string& expected) {
    try {
        run();
        FAIL() << "expected " << expected;
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(e.what(), expected);
        EXPECT_EQ(dynamic_cast<const std::nested_exception*>(&e), nullptr);
    }
}

template<typename Out, typename Make>
void checkRefusedGraph(Make make, const std::string& prefix, const std::string& limit) {
    const auto error = std::format("{}: the snapshot holds 8 samples, more than the {} of 4", prefix, limit);
    SCOPED_TRACE(error);
    const auto graph = [&make](const auto& in, std::size_t width) {
        return std::tuple{EWMANode::make("a", in, 0.5), make(in, width), EWMANode::make("b", in, 0.25)};
    };
    EvalContext ctx;
    const auto values = [&ctx](const auto& nodes) {
        const auto& [a, w, b] = nodes;
        return std::tuple{get_value<double>(a->eval(ctx)), get_value<Out>(w->eval(ctx)),
                          get_value<double>(b->eval(ctx))};
    };

    auto source = alwaysFiringInput();
    auto saved = graph(source, 8);
    for (int k = 1; k <= 20; ++k) { source->set(k); values(saved); }
    const auto& [sa, sw, sb] = saved;
    InMemoryStateStore store;
    store.save({sa, sw, sb});

    auto in = alwaysFiringInput();
    auto target = graph(in, 4);
    auto twin = graph(in, 4);
    for (int k = 1; k <= 3; ++k) { in->set(k); values(target); values(twin); }
    const auto& [a, w, b] = target;
    expectPlainError([&] { store.restore({a, w, b}); }, error);
    EXPECT_FALSE(a->dirty());
    EXPECT_FALSE(w->dirty());
    EXPECT_FALSE(b->dirty());
    EXPECT_EQ(values(target), values(twin));
    for (int k = 4; k <= 12; ++k) {
        in->set(k);
        EXPECT_EQ(values(target), values(twin)) << "sample " << k;
    }
}

nlohmann::json savedJson(const StatefulNodePtr& node) {
    auto obj = nlohmann::json::object();
    dag::detail::JsonNodeState bag(obj, "node 'n'", true);
    node->saveState(bag);
    return obj;
}

} // namespace

TEST(InMemoryStoreTests, ARefusedRestoreLeavesEveryNodeAsItWas) {
    checkRefusedGraph<double>(
        [](const auto& in, auto w) { return RollingSumNode::make("w", in, w); },
        "RollingSumNode 'w'", "window");
    checkRefusedGraph<double>(
        [](const auto& in, auto w) { return RollingStats::make("w", in, w); },
        "RollingStats 'w'", "window");
    checkRefusedGraph<double>(
        [](const auto& in, auto w) { return DelayNode<double>::make("w", in, w); },
        "DelayNode 'w'", "delay");
    checkRefusedGraph<std::deque<double>>(
        [](const auto& in, auto w) { return WindowNode<double>::make("w", in, w); },
        "WindowNode 'w'", "capacity");
    checkRefusedGraph<double>(
        [](const auto& in, auto w) { return ZScoreNode::make("w", in, w); },
        "RollingStats 'w.stats'", "window");
    checkRefusedGraph<double>(
        [](const auto& in, auto w) { return OutlierGateNode::make("w", in, w); },
        "RollingStats 'w.stats'", "window");
}

TEST(InMemoryStoreTests, ARestoreThatThrowsPutsBackTheNodeThatThrew) {
    InMemoryStateStore store;
    store.save({withoutCount("n", 7)});
    auto n = LevelNode::make("n", 1);
    expectPlainError([&] { store.restore({n}); }, "INodeState: node 'n': key absent: 'count'");
    EXPECT_EQ(n->level, 1);
}

TEST(InMemoryStoreTests, ARestoreThatThrowsDoesNotTouchANodeTheSnapshotDoesNotHold) {
    InMemoryStateStore store;
    store.save({LevelNode::make("p", 5), withoutCount("r", 9), LevelNode::make("after", 10)});
    auto p = LevelNode::make("p", 1);
    auto x = LevelNode::make("x", 3);
    auto r = LevelNode::make("r", 2);
    auto after = LevelNode::make("after", 4);
    EvalContext ctx;
    for (const auto& node : {p, x, r, after}) node->eval(ctx);
    expectPlainError([&] { store.restore({p, x, r, after}); }, "INodeState: node 'r': key absent: 'count'");
    EXPECT_TRUE(p->dirty());
    EXPECT_EQ(p->level, 1);
    EXPECT_FALSE(x->dirty());
    EXPECT_EQ(x->level, 3);
    EXPECT_EQ(r->level, 2);
    EXPECT_FALSE(after->dirty());
    EXPECT_EQ(after->level, 4);
}

TEST(InMemoryStoreTests, ARefusedRestorePutsBackANodeReachedTwice) {
    auto source = alwaysFiringInput();
    auto savedZ = ZScoreNode::make("z", source, 4);
    auto savedS = RollingStats::make("s", source, 8);
    EvalContext ctx;
    for (int k = 1; k <= 20; ++k) { source->set(k); savedZ->eval(ctx); savedS->eval(ctx); }
    InMemoryStateStore store;
    store.save({savedZ, savedS});

    auto in = alwaysFiringInput();
    auto s = RollingStats::make("s", in, 4);
    auto z = ZScoreNode::make("z", in, s);
    auto twinS = RollingStats::make("s", in, 4);
    auto twinZ = ZScoreNode::make("z", in, twinS);
    for (int k = 1; k <= 3; ++k) { in->set(k); z->eval(ctx); twinZ->eval(ctx); }
    expectPlainError([&] { store.restore({z, s}); },
                     "RollingStats 's': the snapshot holds 8 samples, more than the window of 4");
    EXPECT_EQ(s->count(), 3u);
    EXPECT_EQ(s->mean(), 2.);
    for (int k = 4; k <= 12; ++k) {
        in->set(k);
        EXPECT_EQ(get_value<double>(z->eval(ctx)), get_value<double>(twinZ->eval(ctx)));
        EXPECT_EQ(get_value<double>(s->eval(ctx)), get_value<double>(twinS->eval(ctx)));
    }
}

TEST(InMemoryStoreTests, ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo) {
    for (bool missingCount : {false, true}) {
        SCOPED_TRACE(missingCount);
        auto source = alwaysFiringInput();
        auto savedQ = EWMANode::make("q", source, 0.5);
        feed(source, savedQ, {20, 30});
        InMemoryStateStore store;
        store.save({LevelNode::make("p", 5), savedQ, withoutCount("r", 9)});
        auto p = LevelNode::make("p", 1);
        if (missingCount) p->saveCount = false;
        else p->refuseAt = 2;
        auto in = alwaysFiringInput();
        auto q = EWMANode::make("q", in, 0.5);
        auto twin = EWMANode::make("q", in, 0.5);
        auto r = LevelNode::make("r", 2);
        EvalContext ctx;
        in->set(4); q->eval(ctx); twin->eval(ctx);
        const std::string original = "INodeState: node 'r': key absent: 'count'";
        try {
            store.restore({p, q, r});
            FAIL() << "accepted a snapshot missing r's count";
        } catch (const std::runtime_error& e) {
            const auto rollback = missingCount ? "INodeState: node 'p': key absent: 'count'"
                                               : "LevelNode 'p' refuses restore 2";
            EXPECT_EQ(e.what(), std::format("IStateStore: the restore threw ({}), and node 'p' threw when put back "
                                            "({}): the nodes hold part of the snapshot", original, rollback));
            expectPlainError([&] { std::rethrow_if_nested(e); }, original);
        }
        EXPECT_EQ(p->level, missingCount ? 1 : 5);
        EXPECT_EQ(r->level, 2);
        in->set(8);
        EXPECT_EQ(get_value<double>(q->eval(ctx)), get_value<double>(twin->eval(ctx)));
    }
}

TEST(InMemoryStoreTests, AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack) {
    for (bool restoreInt : {false, true}) {
        for (bool putBackInt : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "restore int: " << restoreInt << ", put-back int: " << putBackInt);
            InMemoryStateStore store;
            store.save({LevelNode::make("p", 6), withoutCount("r", 9)});
            auto p = LevelNode::make("p", 1);
            if (putBackInt) {
                p->refuseAt = 2;
                p->refusal = std::make_exception_ptr(7);
            }
            auto r = LevelNode::make("r", 2);
            if (restoreInt) {
                r->refuseAt = 1;
                r->refusal = std::make_exception_ptr(7);
            }
            const std::string absent = "INodeState: node 'r': key absent: 'count'";
            const std::string nonStd = "an exception that is not a std::exception";
            try {
                store.restore({p, r});
                FAIL() << "accepted refused snapshot";
            } catch (int value) {
                EXPECT_TRUE(restoreInt);
                EXPECT_FALSE(putBackInt);
                EXPECT_EQ(value, 7);
            } catch (const std::runtime_error& e) {
                if (putBackInt) {
                    EXPECT_EQ(e.what(), std::format("IStateStore: the restore threw ({}), and node 'p' threw when put "
                                                    "back ({}): the nodes hold part of the snapshot",
                                                    restoreInt ? nonStd : absent, nonStd));
                    if (restoreInt) {
                        try {
                            std::rethrow_if_nested(e);
                            FAIL() << "restore's exception was not nested";
                        } catch (int value) {
                            EXPECT_EQ(value, 7);
                        }
                    } else {
                        expectPlainError([&] { std::rethrow_if_nested(e); }, absent);
                    }
                } else {
                    EXPECT_FALSE(restoreInt);
                    EXPECT_EQ(e.what(), absent);
                }
            }
            EXPECT_EQ(p->level, putBackInt ? 6 : 1);
            EXPECT_EQ(r->level, 2);
        }
    }
}

TEST(InMemoryStoreTests, ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot) {
    InMemoryStateStore store;
    store.save({LevelNode::make("p", 5), LevelNode::make("q", 9)});
    auto p = LevelNode::make("p", 1);
    auto q = LevelNode::make("q", 2);
    q->refusePublish = true;
    expectPlainError([&] { store.restore({p, q}); }, "LevelNode 'q' refuses to publish");
    EXPECT_EQ(p->level, 5);
    EXPECT_EQ(q->level, 9);
}

TEST(NodeStateTests, EveryStatefulNodeTakesBackWhatItSaved) {
    for (const auto& row : stateful_node_rows::everyStatefulNode()) {
        for (auto size : row.sizes) {
            for (int count = 0; count <= 40; ++count) {
                SCOPED_TRACE(::testing::Message() << row.name << " size " << size << " after " << count);
                auto direct = row.make("n", size);
                auto rollback = row.make("n", size);
                for (int k = 1; k <= count; ++k) { direct.push(k); rollback.push(k); }
                auto before = savedJson(direct.node);
                InMemoryStateStore store;
                store.save({direct.node});
                ASSERT_TRUE(store.restore({direct.node}));
                EXPECT_EQ(savedJson(direct.node), before);

                auto r = LevelNode::make("r", 1);
                r->refuseAt = 1;
                store.save({rollback.node, r});
                expectPlainError([&] { store.restore({rollback.node, r}); }, "LevelNode 'r' refuses restore 1");
                EXPECT_EQ(savedJson(rollback.node), before);
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// WindowNode save/restore
// ─────────────────────────────────────────────────────────────────────────────

TEST(NodeStateTests, WindowNodeSaveRestore) {
    auto inp  = Input<double>::make("x", 0.0);
    auto win  = WindowNode<double>::make("win", inp, 4);
    feed(inp, win, {10.0, 20.0, 30.0});

    InMemoryStateStore store;
    store.save({win});

    auto inp2 = Input<double>::make("x", 0.0);
    auto win2 = WindowNode<double>::make("win", inp2, 4);
    store.restore({win2});

    EXPECT_EQ(win->window(), win2->window());
}

// Check the node's refusal alone, then the store's rollback.
template<typename Make, typename Observe>
static void checkOversizedRestore(Make make, Observe observe, const std::string& prefix,
                                  const std::string& limit) {
    for (const std::size_t width : {5u, 8u}) {
        SCOPED_TRACE(width);
        auto source = alwaysFiringInput();
        auto wide = make(source, width);
        EvalContext ctx;
        for (int k = 1; k <= 20; ++k) {
            source->set(k == 20 ? 1000.0 : k);
            wide->eval(ctx);
        }
        InMemoryStateStore store;
        store.save({wide});
        auto input = alwaysFiringInput();
        auto node = make(input, 4);
        auto twin = make(input, 4);
        for (int k = 1; k <= 3; ++k) {
            input->set(k);
            node->eval(ctx);
            twin->eval(ctx);
        }
        expectRefusedAlone(*wide, *node);
        try {
            store.restore({node});
            FAIL() << "accepted an oversized snapshot";
        } catch (const std::runtime_error& e) {
            EXPECT_EQ(e.what(), std::format("{}: the snapshot holds {} samples, more than the {} of 4",
                                            prefix, width, limit));
        }
        EXPECT_EQ(observe(node, ctx), observe(twin, ctx));
        for (int k = 4; k <= 12; ++k) {
            input->set(k);
            node->eval(ctx);
            twin->eval(ctx);
            EXPECT_EQ(observe(node, ctx), observe(twin, ctx));
        }
    }
}

TEST(NodeStateTests, RollingStatsRefusesASnapshotOfALargerWindow) {
    checkOversizedRestore(
        [](const auto& in, std::size_t w) { return RollingStats::make("rolling.stats", in, w); },
        [](const auto& n, EvalContext&) {
            return std::tuple{n->count(), n->mean(), n->variance(), n->prevMean(), n->prevStddev()};
        }, "RollingStats 'rolling.stats'", "window");
}

TEST(NodeStateTests, DelayNodeRefusesASnapshotOfALongerDelay) {
    checkOversizedRestore(
        [](const auto& in, std::size_t w) { return DelayNode<double>::make("delay", in, w); },
        [](const auto& n, EvalContext& ctx) {
            return std::tuple{n->bufferedCount(), n->isWarm(), get_value<double>(n->eval(ctx))};
        }, "DelayNode 'delay'", "delay");
}

TEST(NodeStateTests, WindowNodeRefusesASnapshotOfALargerCapacity) {
    const auto make = [](const auto& in, std::size_t w) { return WindowNode<double>::make("window", in, w); };
    checkOversizedRestore(make, [](const auto& n, EvalContext&) { return n->window(); },
                          "WindowNode 'window'", "capacity");
    auto input = alwaysFiringInput();
    auto full = make(input, 4);
    feed(input, full, {1, 2, 3, 4});
    InMemoryStateStore store;
    store.save({full});
    auto restored = make(input, 4);
    ASSERT_TRUE(store.restore({restored}));
    EXPECT_EQ(restored->window(), full->window());
}

TEST(NodeStateTests, OutlierGateRefusesASnapshotOfALargerWindow) {
    checkOversizedRestore(
        [](const auto& in, std::size_t w) { return OutlierGateNode::make("gate", in, w, 3.0); },
        [](const auto& n, EvalContext& ctx) {
            return std::pair{n->lastWasOutlier(), get_value<double>(n->eval(ctx))};
        }, "RollingStats 'gate.stats'", "window");
}

// ─────────────────────────────────────────────────────────────────────────────
// InMemoryStateStore — what it logs
// ─────────────────────────────────────────────────────────────────────────────

TEST(InMemoryStoreLogTests, ASaveLogsNothing) {
    InMemoryStateStore store;
    const LogCapture log;
    store.save({LevelNode::make("a", 1), LevelNode::make("b", 2), LevelNode::make("c", 3)});
    EXPECT_TRUE(log.records().empty()) << log.text();
}

TEST(InMemoryStoreLogTests, AFullRestoreLogsNothing) {
    InMemoryStateStore store;
    store.save({LevelNode::make("a", 1), LevelNode::make("b", 2), LevelNode::make("c", 3)});
    const auto a = LevelNode::make("a", 0);
    const auto b = LevelNode::make("b", 0);
    const auto c = LevelNode::make("c", 0);
    const LogCapture log;
    ASSERT_TRUE(store.restore({a, b, c}));
    EXPECT_TRUE(log.records().empty()) << log.text();
    EXPECT_EQ(c->level, 3);
}

TEST(InMemoryStoreLogTests, ARestoreWithNodesMissingWarnsOnceAndNamesEachAtDebug) {
    InMemoryStateStore store;
    store.save({LevelNode::make("c", 3)});
    const auto a = LevelNode::make("a", 0);
    const auto b = LevelNode::make("b", 0);
    const auto c = LevelNode::make("c", 0);
    const LogCapture log;
    ASSERT_TRUE(store.restore({a, b, c}));

    using Level = LogCapture::Level;
    EXPECT_EQ(log.records().size(), 3U) << log.text();
    EXPECT_EQ(log.countFrom(Level::warn), 1U) << log.text();
    EXPECT_EQ(log.count(Level::warn,
                        "InMemoryStateStore: 2 of 3 nodes have no saved state — starting cold"), 1U)
        << log.text();
    EXPECT_EQ(log.count(Level::info), 0U) << log.text();
    EXPECT_EQ(log.count(Level::debug), 2U) << log.text();
    EXPECT_EQ(log.count(Level::debug, "InMemoryStateStore: no saved state for node 'a'"), 1U) << log.text();
    EXPECT_EQ(log.count(Level::debug, "InMemoryStateStore: no saved state for node 'b'"), 1U) << log.text();
    EXPECT_EQ(a->level, 0);
    EXPECT_EQ(b->level, 0);
    EXPECT_EQ(c->level, 3);
}

TEST(InMemoryStoreLogTests, ARestoreThatANodeRefusesLogsNoMissingNode) {
    InMemoryStateStore store;
    store.save({LevelNode::make("r", 9)});
    const auto missing = LevelNode::make("missing", 0);
    const auto r = LevelNode::make("r", 2);
    r->refuseAt = 1;
    const LogCapture log;
    EXPECT_THROW(store.restore({missing, r}), std::runtime_error);
    EXPECT_TRUE(log.records().empty()) << log.text();
    EXPECT_EQ(r->level, 2);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
