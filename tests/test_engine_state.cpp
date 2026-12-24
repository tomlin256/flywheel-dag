// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_engine_state.cpp — unit tests for Engine::setStateStore/saveState/restoreState
//
// Covers cold stores, restart and rewind against a running twin, pending input,
// output delivery, and custom stores that leave nodes for the engine to finish.

#include <gtest/gtest.h>

#include "flywheel/dag_compute_module.hpp"
#include "flywheel/dag.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_timeseries.hpp"

#include <atomic>
#include <barrier>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>

using namespace dag;
using namespace dag::async;
using namespace dag::ts;

// ─────────────────────────────────────────────────────────────────────────────
// Helper: a simple module that owns one EWMA node over a shared Input<double>
// ─────────────────────────────────────────────────────────────────────────────
struct EwmaModule : public IComputeModule {
    std::string                        name_;
    std::shared_ptr<Input<double>>     inp_;
    std::shared_ptr<EWMANode>          ewma_;
    double                             alpha_;

    EwmaModule(std::string name,
               std::shared_ptr<Input<double>> inp,
               double alpha)
        : name_(std::move(name)), inp_(std::move(inp)), alpha_(alpha) {}

    std::string name() const override { return name_; }

    void wire(Engine& engine) override {
        ewma_ = EWMANode::make(name_ + ".ewma", inp_, alpha_);
        // Registered as an output so Engine::discoverStatefulNodes() reaches it.
        // The callback is a no-op: this test drives eval() itself.
        engine.addOutput<double>(ewma_, [](const double&) {});
    }
};

// Warm an EWMA by feeding values into inp and evaluating ewma manually
static void warmEwma(const std::shared_ptr<Input<double>>& inp,
                     const std::shared_ptr<EWMANode>& ewma,
                     const std::vector<double>& values)
{
    EvalContext ctx;
    for (double v : values) { inp->set(v); ewma->eval(ctx); }
}

// ─────────────────────────────────────────────────────────────────────────────
// Strategy: warm an EWMA through N values and save its state.  Build a fresh
// EWMA (cold), restore into it.  Feed the same M values to both original and
// restored; outputs must match.
// ─────────────────────────────────────────────────────────────────────────────
TEST(EngineStateTests, SaveRestoreRoundtrip) {
    const double alpha = 0.3;
    const std::vector<double> warmValues = {10.0, 15.0, 12.0, 18.0, 11.0};
    const std::vector<double> extraValues = {9.0, 14.0, 16.0};

    // Original engine — warm then save
    auto inp1 = Input<double>::make("x", 0.0);
    auto mod1 = std::make_shared<EwmaModule>("ewma", inp1, alpha);

    Engine e1;
    e1.install(mod1);

    auto store = std::make_shared<InMemoryStateStore>();
    e1.setStateStore(store);

    warmEwma(inp1, mod1->ewma_, warmValues);
    e1.saveState();

    // Restored engine
    auto inp2 = Input<double>::make("x2", 0.0);
    auto mod2 = std::make_shared<EwmaModule>("ewma", inp2, alpha);

    Engine e2;
    e2.install(mod2);
    e2.setStateStore(store);
    EXPECT_TRUE(e2.restoreState());

    // Feed extra values to both
    EvalContext ctx;
    for (double v : extraValues) {
        inp1->set(v); mod1->ewma_->eval(ctx);
        inp2->set(v); mod2->ewma_->eval(ctx);
    }

    EXPECT_NEAR(get_value<double>(mod1->ewma_->eval(ctx)),
                get_value<double>(mod2->ewma_->eval(ctx)), 1e-9);
}

TEST(EngineStateTests, NoStoreSaveIsNoop) {
    auto inp = Input<double>::make("x", 0.0);
    auto mod = std::make_shared<EwmaModule>("ewma", inp, 0.5);

    Engine engine;
    engine.install(mod);
    // No store set — must not throw
    EXPECT_NO_THROW(engine.saveState());
}

TEST(EngineStateTests, NoStoreRestoreReturnsFalse) {
    auto inp = Input<double>::make("x", 0.0);
    auto mod = std::make_shared<EwmaModule>("ewma", inp, 0.5);

    Engine engine;
    engine.install(mod);
    EXPECT_FALSE(engine.restoreState());
}

// Store set but no prior save: the store's restore() returns false.
TEST(EngineStateTests, RestoreReturnsFalseOnCold) {
    auto inp = Input<double>::make("x", 0.0);
    auto mod = std::make_shared<EwmaModule>("ewma", inp, 0.5);

    Engine engine;
    engine.install(mod);
    engine.setStateStore(std::make_shared<InMemoryStateStore>());
    EXPECT_FALSE(engine.restoreState());
}

TEST(EngineStateTests, RestoreReturnsTrueAfterSave) {
    auto inp = Input<double>::make("x", 0.0);
    auto mod = std::make_shared<EwmaModule>("ewma", inp, 0.5);

    Engine engine;
    engine.install(mod);
    auto store = std::make_shared<InMemoryStateStore>();
    engine.setStateStore(store);

    engine.saveState();
    EXPECT_TRUE(engine.restoreState());
}

namespace {
using Json = nlohmann::json;
using Nodes = std::vector<StatefulNodePtr>;

Json graphState(const Nodes& nodes) {
    Json snapshot = Json::object();
    for (const auto& node : nodes) {
        const auto name = std::dynamic_pointer_cast<INode>(node)->name();
        auto& obj = snapshot[name] = Json::object();
        dag::detail::JsonNodeState state(obj, name, true);
        node->saveState(state);
    }
    return snapshot;
}

class LegacyBag final : public INodeState {
public:
    explicit LegacyBag(INodeState& bag) : bag_(bag) {}
    Value& operator[](std::string_view key) override { return bag_[key]; }
    const Value& operator[](std::string_view key) const override { return std::as_const(bag_)[key]; }
    INodeState& sub(std::string_view key) override { return bag_.sub(key); }
    const INodeState& sub(std::string_view key) const override { return std::as_const(bag_).sub(key); }
private:
    INodeState& bag_;
};

// A store may only apply state bags, or it may finish a subset of its nodes.
class PartialStore final : public IStateStore {
public:
    Json snapshot;
    std::string finish;
    bool succeed = true;
    bool fail = false;
    bool legacy = false;
    void save(const Nodes& nodes) override { snapshot = graphState(nodes); }
    bool restore(const Nodes& nodes) override {
        for (const auto& node : nodes) {
            const auto name = std::dynamic_pointer_cast<INode>(node)->name();
            if (!snapshot.contains(name)) continue;
            dag::detail::JsonNodeState state(snapshot.at(name), name, true);
            if (legacy) node->restoreState(LegacyBag(state));
            else node->restoreState(state);
            if (name == finish) finishRestore({node});
        }
        if (fail) throw std::runtime_error("store failed");
        return succeed;
    }
};

struct SumGraph {
    Engine engine;
    std::shared_ptr<AsyncInput<double>> input = AsyncInput<double>::make("x");
    std::shared_ptr<RollingSumNode> sum = RollingSumNode::make("sum", input, 8);
    std::vector<double> delivered;
    explicit SumGraph(const std::shared_ptr<IStateStore>& store) {
        engine.addSource(input);
        engine.addOutput<double>(sum, [this](double v) { delivered.push_back(v); });
        engine.setStateStore(store);
    }
    void push(double x) { input->post(x); engine.step(); }
};

TEST(EngineStateTests, ARestoredNodeTakesNoSampleAtAStepThatBringsItNone) {
    auto store = std::make_shared<InMemoryStateStore>();
    SumGraph original(store);
    for (double x : {1., 2., 3.}) original.push(x);
    original.engine.saveState();
    SumGraph fresh(store);
    ASSERT_TRUE(fresh.engine.restoreState());
    fresh.engine.step();
    fresh.engine.step();
    EXPECT_EQ(fresh.sum->filled(), 3U);
    EXPECT_EQ(fresh.delivered, (std::vector<double>{6.}));
    fresh.push(10.);
    EXPECT_EQ(fresh.sum->filled(), 4U);
    EXPECT_EQ(fresh.delivered, (std::vector<double>{6., 16.}));
}

// A Samples::Present window through an engine: a restored window delivers its
// mean once, takes nothing at steps that bring no sample or an empty one, and
// goes on from the restored samples at the next present one.
TEST(EngineStateTests, ARestoredPresentWindowTakesNoSampleFromAnEmptyDelivery) {
    using Sample = std::optional<double>;
    struct PresentGraph {
        Engine engine;
        std::shared_ptr<AsyncInput<Sample>> input = AsyncInput<Sample>::make("x", std::nullopt);
        RollingStatsPtr stats = RollingStats::make("stats", input, 8, nullptr, Samples::Present);
        std::vector<double> delivered;
        explicit PresentGraph(const std::shared_ptr<IStateStore>& store) {
            engine.addSource(input);
            engine.addOutput<double>(stats, [this](double v) { delivered.push_back(v); });
            engine.setStateStore(store);
        }
        void push(const Sample& x) { input->post(x); engine.step(); }
    };

    auto store = std::make_shared<InMemoryStateStore>();
    PresentGraph original(store);
    for (const Sample& x : {Sample{}, Sample{1.}, Sample{}, Sample{3.}}) original.push(x);
    EXPECT_EQ(original.delivered, (std::vector<double>{0., 1., 2.}));
    original.engine.saveState();

    PresentGraph fresh(store);
    ASSERT_TRUE(fresh.engine.restoreState());
    fresh.engine.step();
    fresh.push(std::nullopt);
    fresh.push(std::nullopt);
    EXPECT_EQ(fresh.stats->filled(), 2U);
    EXPECT_EQ(fresh.delivered, (std::vector<double>{2.}));
    fresh.push(8.);
    EXPECT_EQ(fresh.stats->filled(), 3U);
    EXPECT_EQ(fresh.delivered, (std::vector<double>{2., 4.}));
}

TEST(EngineStateTests, AGraphGivenAnEarlierSnapshotDeliversItsValueAtTheNextStep) {
    SumGraph graph(std::make_shared<InMemoryStateStore>());
    for (double x : {1., 2., 3.}) graph.push(x);
    graph.engine.saveState();
    graph.push(4.);
    graph.push(5.);
    graph.delivered.clear();
    ASSERT_TRUE(graph.engine.restoreState());
    graph.engine.step();
    graph.push(10.);
    EXPECT_EQ(graph.delivered, (std::vector<double>{6., 16.}));
    EXPECT_EQ(graph.sum->filled(), 4U);
}

TEST(EngineStateTests, ARestoreInsideACycleIsRefused) {
    SumGraph graph(std::make_shared<InMemoryStateStore>());
    graph.push(10.);
    graph.engine.saveState();
    graph.engine.addOutput<double>(graph.sum, [&](double) {
        try {
            graph.engine.restoreState();
            FAIL() << "restored inside a cycle";
        } catch (const std::runtime_error& e) {
            EXPECT_STREQ(e.what(), "Engine::restoreState() called during a cycle");
        }
    });
    for (double x : {20., 5., 1.}) graph.push(x);
    EXPECT_EQ(graph.sum->sum(), 36.);
    EXPECT_EQ(graph.sum->filled(), 4U);
}

TEST(EngineStateTests, ASaveInsideACycleIsRefusedEvenWithoutAStore) {
    for (bool withStore : {false, true}) {
        Engine engine;
        auto input = Input<double>::make("x", 1.);
        auto store = std::make_shared<InMemoryStateStore>();
        if (withStore) engine.setStateStore(store);
        unsigned calls = 0;
        engine.addOutput<double>(input, [&](double) {
            ++calls;
            try {
                engine.saveState();
                FAIL() << "saved inside a cycle";
            } catch (const std::runtime_error& e) {
                EXPECT_STREQ(e.what(), "Engine::saveState() called during a cycle");
            }
        });
        engine.step();
        EXPECT_EQ(calls, 1U);
        EXPECT_FALSE(store->hasSavedState());
        EXPECT_NO_THROW(engine.saveState());
    }
}

TEST(EngineStateTests, SnapshotsAndCyclesDoNotOverlap) {
    struct ProbeStore final : IStateStore {
        std::atomic<int>& active;
        std::atomic<bool>& overlap;
        ProbeStore(std::atomic<int>& a, std::atomic<bool>& o) : active(a), overlap(o) {}
        void probe() const {
            if (active.fetch_add(1) != 0) overlap = true;
            std::this_thread::yield();
            --active;
        }
        void save(const Nodes&) override { probe(); }
        bool restore(const Nodes&) override { probe(); return false; }
    };
    std::atomic<int> active{0};
    std::atomic<bool> overlap{false};
    Engine engine;
    auto input = AsyncInput<double>::make("x");
    engine.addSource(input);
    engine.addOutput<double>(input, [&](double) {
        if (active.fetch_add(1) != 0) overlap = true;
        std::this_thread::yield();
        --active;
    });
    engine.setStateStore(std::make_shared<ProbeStore>(active, overlap));
    std::barrier start(3);
    std::thread cycles([&] {
        start.arrive_and_wait();
        for (int i = 0; i < 2000; ++i) {
            input->post(static_cast<double>(i));
            engine.step();
        }
    });
    std::thread saves([&] {
        start.arrive_and_wait();
        for (int i = 0; i < 2000; ++i) engine.saveState();
    });
    start.arrive_and_wait();
    for (int i = 0; i < 2000; ++i) engine.restoreState();
    cycles.join();
    saves.join();
    EXPECT_FALSE(overlap.load());
}

TEST(EngineStateTests, SaveAndRestoreWhileRunIsActive) {
    Engine engine;
    auto input = AsyncInput<double>::make("x");
    auto sum = RollingSumNode::make("sum", input, 8);
    auto store = std::make_shared<InMemoryStateStore>();
    engine.addSource(input);
    engine.setStateStore(store);
    std::promise<double> first, second, restored;
    int calls = 0;
    engine.addOutput<double>(sum, [&](double value) {
        switch (++calls) {
        case 1: first.set_value(value); break;
        case 2: second.set_value(value); break;
        case 3: restored.set_value(value); engine.stop(); break;
        default: break;
        }
    });
    input->post(1.);
    std::thread runner([&] { engine.run(); });
    EXPECT_EQ(first.get_future().get(), 1.);
    engine.saveState();
    input->post(2.);
    EXPECT_EQ(second.get_future().get(), 3.);
    EXPECT_TRUE(engine.restoreState());
    engine.poke();
    EXPECT_EQ(restored.get_future().get(), 1.);
    runner.join();
}

TEST(EngineStateTests, ConcurrentRollingStatsSavesProduceRestorableState) {
    Engine engine;
    auto input = AsyncInput<double>::make("x");
    auto stats = RollingStats::make("stats", input, 64);
    engine.addSource(input);
    engine.addOutput<double>(stats, [](double) {});
    engine.setStateStore(std::make_shared<InMemoryStateStore>());
    std::barrier start(2);
    std::thread cycles([&] {
        start.arrive_and_wait();
        for (int i = 1; i <= 3000; ++i) {
            input->post(static_cast<double>(i));
            engine.step();
        }
    });
    start.arrive_and_wait();
    for (int i = 0; i < 3000; ++i) engine.saveState();
    cycles.join();
    EXPECT_TRUE(engine.restoreState());
}

TEST(EngineStateTests, SnapshotReentryIsRefusedAndThrowReleasesTheBoundary) {
    struct ReenteringStore final : IStateStore {
        Engine& engine;
        bool reenter = true;
        explicit ReenteringStore(Engine& e) : engine(e) {}
        void save(const Nodes&) override {
            if (!reenter) return;
            EXPECT_THROW(engine.saveState(), std::runtime_error);
            EXPECT_THROW(engine.restoreState(), std::runtime_error);
            EXPECT_THROW(engine.step(), std::runtime_error);
            throw std::runtime_error("store failed");
        }
        bool restore(const Nodes&) override { return false; }
    };
    Engine engine;
    auto store = std::make_shared<ReenteringStore>(engine);
    engine.setStateStore(store);
    EXPECT_THROW(engine.saveState(), std::runtime_error);
    store->reenter = false;
    EXPECT_NO_THROW(engine.step());
    EXPECT_NO_THROW(engine.saveState());
}

TEST(EngineStateTests, FeedbackRestartPreservesConsumedAndPendingSamples) {
    struct Graph {
        Engine engine;
        dag::InputPtr<double> x = Input<double>::make("x", 0.);
        dag::InputPtr<double> y;
        std::shared_ptr<EWMANode> avg = EWMANode::make("avg", x, 0.5);
        std::shared_ptr<RollingSumNode> sum = RollingSumNode::make("sum", y, 4);
        std::vector<double> reported;
        Graph(const std::shared_ptr<IStateStore>& store, bool feedbackFirst)
            : y(Input<double>::make("y", 0., feedbackFirst ? nullptr : std::make_shared<AlwaysChangedPolicy>())) {
            engine.setStateStore(store);
            if (feedbackFirst) engine.addFeedback(avg, y);
            engine.addOutput<double>(sum, [](double) {});
            if (!feedbackFirst) engine.addFeedback(avg, y);
            engine.addOutput<double>(avg, [this](double v) { reported.push_back(v); });
        }
    };
    for (bool feedbackFirst : {true, false}) {
        SCOPED_TRACE(feedbackFirst);
        auto store = std::make_shared<InMemoryStateStore>();
        Graph twin(store, feedbackFirst), fresh(store, feedbackFirst);
        for (double v : {2., 4., 8.}) {
            twin.x->set(v);
            twin.engine.step();
        }
        twin.engine.saveState();
        ASSERT_TRUE(fresh.engine.restoreState());
        EXPECT_EQ(fresh.y->get(), twin.y->get());
        EXPECT_EQ(fresh.y->dirty(), twin.y->dirty());
        for (double next : {0., 0., 16., 0., 32., 0.}) {
            if (next != 0.) { twin.x->set(next); fresh.x->set(next); }
            twin.engine.step();
            fresh.engine.step();
            EXPECT_EQ(fresh.y->get(), twin.y->get());
            EXPECT_EQ(fresh.sum->sum(), twin.sum->sum());
            EXPECT_EQ(fresh.sum->filled(), twin.sum->filled());
        }
        EXPECT_EQ(fresh.reported, (std::vector<double>{5.5, 10.75, 21.375}));
    }
}

TEST(EngineStateTests, FeedbackSnapshotRestoresTheTargetsOwnValue) {
    auto store = std::make_shared<PartialStore>();
    Engine engine;
    auto source = Input<std::string>::make("source", "delivered");
    auto target = Input<std::string>::make("target", "");
    engine.addFeedback(source, target);
    engine.setStateStore(store);
    engine.step();
    target->set("changed independently");
    engine.saveState();
    target->set("later");
    ASSERT_TRUE(engine.restoreState());
    EXPECT_EQ(target->get(), "changed independently");
    EXPECT_TRUE(target->dirty());
    engine.step();
    EXPECT_EQ(target->get(), "changed independently");
}

struct SurveyGraph {
    Engine engine;
    std::shared_ptr<AsyncInput<double>> in = AsyncInput<double>::make("input");
    Json values = Json::object();
    std::vector<std::string> delivered;
    template<typename T>
    void output(const NodePtr& node) {
        engine.addOutput<T>(node, [this, node](const T& v) {
            const auto name = node->name();
            if constexpr (std::is_same_v<T, std::optional<bool>>) {
                values[name] = v ? Json(*v) : Json(nullptr);
            } else {
                values[name] = v;
            }
            delivered.push_back(name);
        });
    }
    explicit SurveyGraph(const std::shared_ptr<IStateStore>& store) {
        engine.setStateStore(store);
        engine.addSource(in);
        output<std::deque<double>>(WindowNode<double>::make("window", in, 8));
        output<double>(RollingStats::make("stats", in, 64));
        output<double>(RollingSumNode::make("sum", in, 8));
        output<std::pair<double,double>>(RollingMinMaxNode::make("range", in, 8));
        auto avg = EWMANode::make("ewma", in, 0.5);
        output<double>(avg);
        output<double>(EWMATickRateNode::make("rate", in, 0.5));
        output<double>(DeltaNode<double>::make("delta", in));
        auto high = ThresholdNode<double>::make("high", in, 5., ThresholdNode<double>::Direction::Above);
        output<bool>(high);
        output<double>(ZScoreNode::make("z", in, 64));
        output<double>(OutlierGateNode::make("gate", in, 64, 1.5));
        output<double>(RateLimiterNode<double>::make("limiter", in, 2.));
        output<bool>(DebounceCountNode::make("debounce", high, 2));
        output<std::optional<bool>>(LatchedDebounceNode::make("latch", high, 2));
        output<double>(DelayNode<double>::make("delay", in, 3));
        output<double>(ComputeNode<double,double>::make("double", {avg},
            [](double x) { return x * 2.; }, InvalidationMode::Lazy));
    }
    void step(int k) {
        delivered.clear();
        if (k % 5 != 0 && k != 21) in->post(static_cast<double>((k * 7) % 17));
        engine.step();
    }
};

static void checkSurvey(bool restart, int warm) {
    auto store = std::make_shared<InMemoryStateStore>();
    SurveyGraph original(store), twin(store), fresh(store);
    for (int k = 1; k <= warm; ++k) { original.step(k); twin.step(k); }
    original.engine.saveState();
    auto& restored = restart ? fresh : original;
    ASSERT_TRUE(restored.engine.restoreState());
    for (int k = warm + 1; k <= warm + 20; ++k) {
        SCOPED_TRACE(k);
        restored.step(k);
        twin.step(k);
        EXPECT_EQ(restored.values, twin.values);
        EXPECT_EQ(graphState(restored.engine.discoverStatefulNodes()), graphState(twin.engine.discoverStatefulNodes()));
        if (restart && k == warm + 1) {
            EXPECT_EQ(restored.delivered.size(), 15U);
        } else {
            EXPECT_EQ(restored.delivered, twin.delivered);
        }
    }
}

TEST(EngineStateTests, AGraphRestoredGoesOnAsOneThatNeverStopped) { checkSurvey(true, 20); }
TEST(EngineStateTests, AGraphGivenBackItsOwnSnapshotGoesOnAsItWas) { checkSurvey(false, 20); }
TEST(EngineStateTests, ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes) { checkSurvey(true, 0); }

TEST(EngineStateTests, AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive) {
    for (const auto* finish : {"", "inner", "outer"}) {
        SCOPED_TRACE(finish);
        auto store = std::make_shared<PartialStore>();
        store->finish = finish;
        Engine engine;
        auto x = Input<double>::make("x", 0.);
        auto inner = RollingSumNode::make("inner", x, 8);
        auto outer = RollingSumNode::make("outer", inner, 8);
        std::vector<double> delivered;
        engine.addOutput<double>(outer, [&](double v) { delivered.push_back(v); });
        engine.setStateStore(store);
        for (double v : {1., 2., 3.}) { x->set(v); engine.step(); }
        engine.saveState();
        x->set(100.);
        engine.step();
        delivered.clear();
        ASSERT_TRUE(engine.restoreState());
        engine.step();
        EXPECT_EQ(outer->filled(), 3U);
        x->set(10.);
        engine.step();
        EXPECT_EQ(delivered, (std::vector<double>{10., 26.}));
        EXPECT_EQ(outer->filled(), 4U);
    }
}

class CountedSum : public StatefulNodeBase<CountedSum, double, double, double> {
public:
    static auto make(std::string name, NodePtr in) {
        auto self = std::shared_ptr<CountedSum>(new CountedSum(std::move(name), std::move(in)));
        wire(self, self->inputs());
        return self;
    }
    double doCompute(double x, double& sum) { sum += x; return sum; }
    void doSaveState(INodeState& s, double sum) const { s["sum"] = sum; }
    void doRestoreState(const INodeState& s, double& sum) { sum = s["sum"].as<double>(); }
    std::optional<double> doRestoredValue(double sum) const {
        ++publishes;
        if (refuse) throw std::runtime_error("cannot publish");
        return sum;
    }
    mutable int publishes = 0;
    bool refuse = false;
private:
    CountedSum(std::string name, NodePtr in) : StatefulNodeBase(std::move(name), std::move(in)) {}
};

struct RefusalGraph {
    Engine engine;
    std::shared_ptr<Input<double>> x = Input<double>::make("x", 0.);
    std::vector<std::pair<std::string, double>> delivered;
    RefusalGraph(std::size_t window, const std::shared_ptr<IStateStore>& store) {
        engine.setStateStore(store);
        for (const auto& node : std::vector<NodePtr>{EWMANode::make("a", x, 0.5),
                 RollingSumNode::make("sum", x, window), EWMANode::make("b", x, 0.25)}) {
            engine.addOutput<double>(node, [this, name = node->name()](double v) {
                delivered.emplace_back(name, v);
            });
        }
    }
    void push(int k) { x->set(k); engine.step(); }
};

void checkRefusedGraph(int taken) {
    auto store = std::make_shared<InMemoryStateStore>();
    RefusalGraph saved(8, store), run(4, store), twin(4, store);
    for (int k = 1; k <= 20; ++k) saved.push(k);
    saved.engine.saveState();
    for (int k = 1; k <= taken; ++k) { run.push(k); twin.push(k); }
    EXPECT_THROW(run.engine.restoreState(), std::runtime_error);
    if (taken != 0) {
        for (const auto& node : run.engine.discoverStatefulNodes()) {
            EXPECT_FALSE(std::dynamic_pointer_cast<INode>(node)->dirty());
        }
        run.engine.step();
        twin.engine.step();
        EXPECT_EQ(run.delivered.size(), 3U * static_cast<std::size_t>(taken));
    }
    for (int k = taken + 1; k <= 30; ++k) { run.push(k); twin.push(k); }
    EXPECT_EQ(run.delivered.size(), 90U);
    EXPECT_EQ(run.delivered, twin.delivered);
}

TEST(EngineStateTests, ARefusedRestoreLeavesAGraphThatHasNotRunAsItWas) { checkRefusedGraph(0); }
TEST(EngineStateTests, ARefusedRestoreLeavesAGraphThatHasRunAsItWas) { checkRefusedGraph(10); }

TEST(EngineStateTests, ANodePutBackIsFinishedByNoRestore) {
    auto store = std::make_shared<InMemoryStateStore>();
    auto x = Input<double>::make("x", 0.);
    auto wide = RollingSumNode::make("w", x, 8);
    auto first = CountedSum::make("first", x), second = CountedSum::make("second", x);
    Engine engine;
    engine.setStateStore(store);
    engine.addOutput<double>(first, [](double) {});
    engine.addOutput<double>(RollingSumNode::make("w", x, 4), [](double) {});
    engine.addOutput<double>(second, [](double) {});
    EvalContext ctx;
    for (int k = 1; k <= 8; ++k) { x->set(k); wide->eval(ctx); }
    store->save({first, wide});
    EXPECT_THROW(engine.restoreState(), std::runtime_error);
    EXPECT_EQ(first->publishes, 0);
    store->save({second});
    ASSERT_TRUE(engine.restoreState());
    EXPECT_EQ(first->publishes, 0);
    EXPECT_EQ(second->publishes, 1);
}

TEST(EngineStateTests, ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep) {
    for (const auto& store : std::vector<std::shared_ptr<IStateStore>>{
             std::make_shared<InMemoryStateStore>(), std::make_shared<PartialStore>()}) {
        auto source = Input<double>::make("source", 0.);
        auto avg = EWMANode::make("a", source, 0.5);
        auto sum = CountedSum::make("b", source);
        EvalContext ctx;
        for (double v : {1., 2., 3.}) { source->set(v); avg->eval(ctx); sum->eval(ctx); }
        store->save({avg, sum});

        auto x = Input<double>::make("x", 1.);
        auto a = EWMANode::make("a", x, 0.5);
        auto b = CountedSum::make("b", x);
        std::vector<std::pair<std::string, double>> delivered;
        Engine engine;
        engine.setStateStore(store);
        engine.addOutput<double>(a, [&](double v) { delivered.emplace_back("a", v); });
        engine.addOutput<double>(b, [&](double v) { delivered.emplace_back("b", v); });
        engine.step();
        delivered.clear();
        b->refuse = true;
        EXPECT_THROW(engine.restoreState(), std::runtime_error);
        engine.step();
        EXPECT_EQ(delivered, (decltype(delivered){{"a", 2.25}}));
    }
}

TEST(EngineStateTests, ANodePutBackSavesWhatItSavedUntilItsNextSample) {
    for (const auto& store : std::vector<std::shared_ptr<IStateStore>>{
             std::make_shared<InMemoryStateStore>(), std::make_shared<PartialStore>()}) {
        auto makeThreshold = [](const NodePtr& input) {
            return ThresholdNode<double>::make("t", input, 3., ThresholdNode<double>::Direction::Above);
        };
        auto source = Input<double>::make("source", 0.);
        auto savedM = CountedSum::make("m", source);
        auto savedD = DeltaNode<double>::make("d", source);
        auto savedT = makeThreshold(source);
        EvalContext ctx;
        for (double v : {1., 4.}) {
            source->set(v); savedM->eval(ctx); savedD->eval(ctx); savedT->eval(ctx);
        }
        store->save({savedM, savedD, savedT});

        auto x = Input<double>::make("x", 0.);
        auto m = CountedSum::make("m", x);
        auto d = DeltaNode<double>::make("d", x);
        auto t = makeThreshold(x);
        Engine engine;
        engine.setStateStore(store);
        engine.addOutput<double>(m, [](double) {});
        engine.addOutput<double>(d, [](double) {});
        engine.addOutput<bool>(t, [](bool) {});
        engine.addOutput<double>(RollingSumNode::make("w", x, 4), [](double) {});
        for (double v : {2., 9.}) { x->set(v); d->eval(ctx); }
        m->refuse = true;
        const auto checkState = [&](double delta) {
            const auto state = graphState({d, t});
            EXPECT_EQ(state.at("d").at("delta"), delta);
            EXPECT_EQ(state.at("t").at("sampled"), true);
        };
        EXPECT_THROW(engine.restoreState(), std::runtime_error);
        checkState(3.);

        auto wide = RollingSumNode::make("w", source, 8);
        for (int k = 1; k <= 10; ++k) { source->set(k); savedD->eval(ctx); wide->eval(ctx); }
        auto other = std::make_shared<InMemoryStateStore>();
        other->save({savedD, makeThreshold(source), wide});
        engine.setStateStore(other);
        try {
            engine.restoreState();
            FAIL() << "accepted a larger window";
        } catch (const std::runtime_error& e) {
            EXPECT_STREQ(e.what(), "RollingSumNode 'w': the snapshot holds 8 samples, more than the window of 4");
        }
        checkState(3.);
        engine.setStateStore(std::make_shared<InMemoryStateStore>());
        EXPECT_FALSE(engine.restoreState());
        checkState(3.);
        x->set(10.);
        engine.step();
        checkState(6.);
    }
}

TEST(EngineStateTests, ANodeRestoredThroughAnEngineIsFinishedOnce) {
    auto memory = std::make_shared<InMemoryStateStore>();
    auto partial = std::make_shared<PartialStore>();
    for (const auto& store : std::vector<std::shared_ptr<IStateStore>>{memory, partial}) {
        Engine engine;
        auto x = Input<double>::make("x", 1.);
        auto n = CountedSum::make("n", x), absent = CountedSum::make("absent", x);
        engine.addOutput<double>(n, [](double) {});
        engine.setStateStore(store);
        engine.step();
        engine.saveState();
        engine.addOutput<double>(absent, [](double) {});
        ASSERT_TRUE(engine.restoreState());
        EXPECT_EQ(n->publishes, 1);
        EXPECT_EQ(absent->publishes, 0);
    }
}

TEST(EngineStateTests, ARestoreThatFailsLeavesNoNodeForALaterOneToFinish) {
    for (bool fail : {false, true}) {
        Engine engine;
        auto x = Input<double>::make("x", 1.);
        auto a = CountedSum::make("a", x), b = CountedSum::make("b", x);
        auto store = std::make_shared<PartialStore>();
        engine.setStateStore(store);
        engine.addOutput<double>(a, [](double) {});
        engine.addOutput<double>(b, [](double) {});
        engine.step();
        engine.saveState();
        auto both = store->snapshot;
        store->snapshot.erase("b");
        store->fail = fail;
        store->succeed = false;
        if (fail) { EXPECT_THROW(engine.restoreState(), std::runtime_error); }
        else { EXPECT_FALSE(engine.restoreState()); }
        store->snapshot = both;
        store->snapshot.erase("a");
        store->fail = false;
        store->succeed = true;
        ASSERT_TRUE(engine.restoreState());
        EXPECT_EQ(a->publishes, 0);
        EXPECT_EQ(b->publishes, 1);
    }
}

TEST(EngineStateTests, ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept) {
    for (const auto& store : std::vector<std::shared_ptr<IStateStore>>{
             std::make_shared<InMemoryStateStore>(), std::make_shared<PartialStore>()}) {
        auto x = Input<double>::make("x", 1.);
        auto a = CountedSum::make("a", x);
        auto d = DeltaNode<double>::make("delta", x);
        auto h = ThresholdNode<double>::make("high", x, 3., ThresholdNode<double>::Direction::Above);
        Engine engine;
        engine.addOutput<double>(a, [](double) {});
        engine.addOutput<double>(d, [](double) {});
        engine.addOutput<bool>(h, [](bool) {});
        engine.setStateStore(store);
        engine.step();
        x->set(4.);
        engine.step();
        engine.saveState();
        x->set(11.);
        engine.step();
        a->refuse = true;
        EXPECT_THROW(engine.restoreState(), std::runtime_error);
        auto snapshot = graphState({d, h});
        EXPECT_EQ(snapshot.at("delta").at("delta"), 3.);
        EXPECT_EQ(snapshot.at("high").at("sampled"), true);
        engine.setStateStore(std::make_shared<InMemoryStateStore>());
        EXPECT_FALSE(engine.restoreState());
        EXPECT_EQ(graphState({d, h}), snapshot);
        x->set(10.);
        engine.step();
        EXPECT_EQ(graphState({d}).at("delta").at("delta"), 6.);
    }
}

TEST(EngineStateTests, ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn) {
    auto store = std::make_shared<InMemoryStateStore>();
    SumGraph original(store);
    for (double n : {1., 2., 3.}) original.push(n);
    original.engine.saveState();
    for (bool pending : {false, true}) {
        auto x = Input<double>::make("x", 3.);
        auto sum = RollingSumNode::make("sum", x, 8);
        Engine engine;
        engine.setStateStore(store);
        std::vector<double> delivered;
        engine.addOutput<double>(sum, [&](double v) { delivered.push_back(v); });
        ASSERT_TRUE(engine.restoreState());
        if (pending) x->set(10.);
        ASSERT_TRUE(engine.restoreState());
        engine.step();
        EXPECT_EQ(delivered, (std::vector<double>{pending ? 16. : 6.}));
        EXPECT_EQ(sum->filled(), pending ? 4U : 3U);
    }
}

TEST(EngineStateTests, ANodeTheSnapshotDoesNotHoldTakesTheSamplesOfAGraphNeverRestored) {
    auto store = std::make_shared<InMemoryStateStore>();
    SumGraph original(store);
    for (double n : {1., 2., 3.}) original.push(n);
    original.engine.saveState();
    for (bool idle : {false, true}) {
        Engine engine;
        auto x = AsyncInput<double>::make("x", 4.);
        auto avg = EWMANode::make("avg", x, 0.5);
        auto sum = RollingSumNode::make("sum", avg, 8);
        engine.addSource(x);
        engine.addOutput<double>(sum, [](double) {});
        engine.setStateStore(store);
        ASSERT_TRUE(engine.restoreState());
        EXPECT_TRUE(avg->dirty());
        if (idle) {
            engine.step();
            EXPECT_EQ(sum->sum(), 6.);
            EXPECT_EQ(sum->filled(), 3U);
        }
        x->post(10.);
        engine.step();
        EXPECT_EQ(sum->sum(), idle ? 13. : 16.);
        EXPECT_EQ(sum->filled(), 4U);
    }
}

TEST(EngineStateTests, ARestoredNodeLetsGoOfWhatItKeptOfItsSources) {
    auto store = std::make_shared<InMemoryStateStore>();
    SumGraph original(store);
    for (double n : {2., 4., 6.}) original.push(n);
    original.engine.saveState();
    for (bool repeat : {false, true}) {
        Engine engine;
        auto x = Input<double>::make("x", 3.);
        auto doubled = ComputeNode<double,double>::make("doubled", {x}, [](double v) { return 2. * v; });
        auto sum = RollingSumNode::make("sum", doubled, 8);
        engine.addOutput<double>(sum, [](double) {});
        engine.setStateStore(store);
        std::weak_ptr<const IValue> prior = x->heldValue();
        ASSERT_TRUE(engine.restoreState());
        if (!repeat) engine.step();
        x->set(5.);
        if (repeat) {
            EXPECT_FALSE(prior.expired());
            ASSERT_TRUE(engine.restoreState());
        }
        EXPECT_TRUE(prior.expired());
        engine.step();
        EXPECT_EQ(sum->sum(), 22.);
        EXPECT_EQ(sum->filled(), 4U);
    }
}

TEST(EngineStateTests, AStoreWhoseNodeStateCannotSayWhetherItHoldsAKeyGivesTheStandIns) {
    auto store = std::make_shared<PartialStore>();
    store->legacy = true;
    SurveyGraph original(store), fresh(store);
    for (int k = 1; k <= 3; ++k) original.step(k);
    original.engine.saveState();
    ASSERT_TRUE(fresh.engine.restoreState());
    fresh.engine.step();
    EXPECT_EQ(fresh.values.at("delta"), 0.);
    EXPECT_EQ(fresh.values.at("delay"), 0.);
    EXPECT_EQ(fresh.values.at("latch"), Json(nullptr));
    auto snapshot = graphState(fresh.engine.discoverStatefulNodes());
    EXPECT_EQ(snapshot.at("latch").at("sampled"), true);
    EXPECT_EQ(snapshot.at("high").at("sampled"), true);
    EXPECT_EQ(snapshot.at("debounce").at("sampled"), true);
}

struct Branches {
    std::shared_ptr<Input<double>> x = Input<double>::make("x", 0.);
    Nodes nodes;
    std::vector<std::shared_ptr<RollingSumNode>> sums;
    Branches() {
        std::vector<NodePtr> parents{EWMANode::make("ewma", x, 0.5),
                                     ZScoreNode::make("z", x, 16),
                                     OutlierGateNode::make("gate", x, 16, 1.)};
        for (const auto& parent : parents) {
            auto sum = RollingSumNode::make(parent->name() + ".sum", parent, 8);
            sums.push_back(sum);
            nodes.push_back(std::dynamic_pointer_cast<IStatefulNode>(parent));
            nodes.push_back(sum);
        }
    }
    void pull() {
        EvalContext ctx;
        for (const auto& sum : sums) sum->eval(ctx);
    }
    void push(double v) { x->set(v); pull(); }
};

TEST(EngineStateTests, NodesRestoredInAnyOrderTakeNoSample) {
    for (bool reverse : {false, true}) {
        for (bool fresh : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "reverse=" << reverse << ", fresh=" << fresh);
            Branches original, restored;
            for (double v : {2., 4., 1.}) original.push(v);
            if (!fresh) { for (double v : {7., 8., 20., 4.}) restored.push(v); }
            auto nodes = restored.nodes;
            if (reverse) std::reverse(nodes.begin(), nodes.end());
            InMemoryStateStore store;
            store.save(original.nodes);
            ASSERT_TRUE(store.restore(nodes));
            restored.pull();
            EXPECT_EQ(graphState(nodes), graphState(original.nodes));
            for (double v : {12., 3.}) {
                original.push(v);
                restored.push(v);
                EXPECT_EQ(graphState(nodes), graphState(original.nodes));
            }
        }
    }
}

TEST(EngineStateTests, AValueSetBeforeARestoreIsTakenOnceAtTheNextStep) {
    for (bool reverse : {false, true}) {
        for (bool read : {false, true}) {
            Branches run, twin;
            for (double n : {1., 2., 3.}) { run.push(n); twin.push(n); }
            auto nodes = run.nodes;
            if (reverse) std::reverse(nodes.begin(), nodes.end());
            InMemoryStateStore store;
            store.save(nodes);
            run.x->set(7.);
            twin.x->set(7.);
            if (read) { EvalContext ctx; run.x->eval(ctx); twin.x->eval(ctx); }
            ASSERT_TRUE(store.restore(nodes));
            run.pull();
            twin.pull();
            EXPECT_EQ(graphState(nodes), graphState(twin.nodes));
            for (double n : {5., 8.}) {
                run.push(n);
                twin.push(n);
                EXPECT_EQ(graphState(nodes), graphState(twin.nodes));
            }
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
