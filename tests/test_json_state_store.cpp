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

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <system_error>

using namespace dag;
using namespace dag::ts;

// ─────────────────────────────────────────────────────────────────────────────
// Helper: temp directory scoped to a test
// ─────────────────────────────────────────────────────────────────────────────
class TempDir {
public:
    TempDir() {
        dir_ = std::filesystem::temp_directory_path()
             / ("flywheel_test_" + std::to_string(std::rand()));
        std::filesystem::create_directories(dir_);
    }
    ~TempDir() { std::filesystem::remove_all(dir_); }
    std::filesystem::path path() const { return dir_; }
    std::filesystem::path file(const std::string& name) const { return dir_ / name; }
private:
    std::filesystem::path dir_;
};

// ─────────────────────────────────────────────────────────────────────────────
// Helper: switch the working directory for one test, and switch back.
// Declare it after the TempDir it enters, so it leaves before that is removed.
// ─────────────────────────────────────────────────────────────────────────────
class WorkingDirectory {
public:
    explicit WorkingDirectory(const std::filesystem::path& dir)
        : previous_(std::filesystem::current_path()) {
        std::filesystem::current_path(dir);
    }
    ~WorkingDirectory() {
        std::error_code ec;   // a destructor must not throw
        std::filesystem::current_path(previous_, ec);
    }
    WorkingDirectory(const WorkingDirectory&)            = delete;
    WorkingDirectory& operator=(const WorkingDirectory&) = delete;
private:
    std::filesystem::path previous_;
};

// ─────────────────────────────────────────────────────────────────────────────
// Helper: build a warmed EWMANode
// ─────────────────────────────────────────────────────────────────────────────
static std::pair<std::shared_ptr<Input<double>>, std::shared_ptr<EWMANode>>
makeWarmEwma(const std::string& name, double alpha, const std::vector<double>& values)
{
    auto inp  = Input<double>::make(name + "_inp", 0.0);
    auto ewma = EWMANode::make(name, inp, alpha);
    EvalContext ctx;
    for (double v : values) { inp->set(v); ewma->eval(ctx); }
    return {inp, ewma};
}

// ─────────────────────────────────────────────────────────────────────────────
// InMemoryStateStore — comprehensive tests
// ─────────────────────────────────────────────────────────────────────────────

TEST(InMemoryStoreTests, SaveRestoreRoundTrip) {
    auto [inp, ewma] = makeWarmEwma("ewma", 0.2, {10, 20, 30, 25});

    InMemoryStateStore store;
    store.save({ewma});
    EXPECT_TRUE(store.hasSavedState());

    auto inp2  = Input<double>::make("ewma_inp2", 0.0);
    auto ewma2 = EWMANode::make("ewma", inp2, 0.2);
    EXPECT_TRUE(store.restore({ewma2}));

    EvalContext ctx;
    inp->set(15.0);  ewma->eval(ctx);
    inp2->set(15.0); ewma2->eval(ctx);
    EXPECT_NEAR(get_value<double>(ewma->eval(ctx)),
                get_value<double>(ewma2->eval(ctx)), 1e-9);
}

TEST(InMemoryStoreTests, RestoreBeforeSaveReturnsFalse) {
    InMemoryStateStore store;
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_FALSE(store.restore({ewma}));
}

TEST(InMemoryStoreTests, UnknownNodeSkipped) {
    // Snapshot contains "x.unknown" not in node list — logged, no throw
    InMemoryStateStore store;
    auto inp1  = Input<double>::make("a_inp", 0.0);
    auto ewma1 = EWMANode::make("ewma.a", inp1, 0.5);
    EvalContext ctx;
    inp1->set(10.0); ewma1->eval(ctx);
    store.save({ewma1});

    // Restore with a different node — ewma1's saved state is ignored
    auto inp2  = Input<double>::make("b_inp", 0.0);
    auto ewma2 = EWMANode::make("ewma.b", inp2, 0.5);
    EXPECT_NO_THROW(store.restore({ewma2}));
    // ewma2 starts cold (no matching key)
    EXPECT_FALSE(ewma2->isInitialized());
}

TEST(InMemoryStoreTests, MissingNodeWarnedNodeCold) {
    // Node list has entry not in snapshot — logged at warn, node stays cold
    InMemoryStateStore store;
    store.save({});  // empty save

    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_TRUE(store.restore({ewma}));  // restore returns true (state exists, even if empty)
    EXPECT_FALSE(ewma->isInitialized());
}

// ─────────────────────────────────────────────────────────────────────────────
// JsonFileStateStore
// ─────────────────────────────────────────────────────────────────────────────

TEST(JsonStoreTests, SaveRestoreRoundTrip) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");

    auto [inp, ewma] = makeWarmEwma("ewma", 0.3, {5, 10, 8, 12, 9});

    {
        JsonFileStateStore store(snapFile);
        store.save({ewma});
        EXPECT_TRUE(std::filesystem::exists(snapFile));
    }

    auto inp2  = Input<double>::make("ewma_inp2", 0.0);
    auto ewma2 = EWMANode::make("ewma", inp2, 0.3);
    {
        JsonFileStateStore store(snapFile);
        EXPECT_TRUE(store.restore({ewma2}));
    }

    EvalContext ctx;
    inp->set(7.0);  ewma->eval(ctx);
    inp2->set(7.0); ewma2->eval(ctx);
    EXPECT_NEAR(get_value<double>(ewma->eval(ctx)),
                get_value<double>(ewma2->eval(ctx)), 1e-9);
}

TEST(JsonStoreTests, NoFileReturnsFalse) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("nonexistent.json"));
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_FALSE(store.restore({ewma}));
}

TEST(JsonStoreTests, AtomicWrite) {
    // save() writes <file>.tmp and renames it into place, so a snapshot is never
    // half-written.
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");

    auto [inp, ewma] = makeWarmEwma("ewma", 0.4, {1, 2, 3});
    JsonFileStateStore store(snapFile);
    store.save({ewma});

    std::ifstream f(snapFile);
    ASSERT_TRUE(f.is_open());
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    EXPECT_FALSE(content.empty());
    // The .tmp was renamed away.
    auto tmpFile = snapFile; tmpFile += ".tmp";
    EXPECT_FALSE(std::filesystem::exists(tmpFile));
}

TEST(JsonStoreTests, VersionMismatchThrows) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    // Write a file with an unsupported version
    {
        std::ofstream out(snapFile);
        out << R"({"version": 99, "saved_at": "2026-01-01T00:00:00Z", "nodes": {}})";
    }
    JsonFileStateStore store(snapFile);
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_THROW(store.restore({ewma}), std::runtime_error);
}

TEST(JsonStoreTests, MalformedJsonThrows) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        std::ofstream out(snapFile);
        out << "this is not json {{{";
    }
    JsonFileStateStore store(snapFile);
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_THROW(store.restore({ewma}), std::runtime_error);
}

TEST(JsonStoreTests, UnknownNodeInFileSkipped) {
    // Snapshot contains node "x.unknown" not in node list — no throw
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        std::ofstream out(snapFile);
        out << R"({
          "version": 1,
          "saved_at": "2026-01-01T00:00:00Z",
          "nodes": {
            "x.unknown": {"ewma": 42.0, "initialized": true}
          }
        })";
    }
    JsonFileStateStore store(snapFile);
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma", inp, 0.5);
    EXPECT_NO_THROW(store.restore({ewma}));
}

TEST(JsonStoreTests, MissingNodeInFileWarnedNodeCold) {
    // Node in DAG list has no entry in snapshot — node starts cold, no throw
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        // Save an empty nodes map
        std::ofstream out(snapFile);
        out << R"({"version": 1, "saved_at": "2026-01-01T00:00:00Z", "nodes": {}})";
    }
    JsonFileStateStore store(snapFile);
    auto inp  = Input<double>::make("x", 0.0);
    auto ewma = EWMANode::make("ewma_missing", inp, 0.5);
    EXPECT_TRUE(store.restore({ewma}));
    EXPECT_FALSE(ewma->isInitialized());
}

TEST(JsonStoreTests, CreatesParentDirectory) {
    TempDir tmp;
    // Point to a deeply nested path that doesn't exist yet
    auto snapFile = tmp.path() / "a" / "b" / "c" / "snap.json";
    EXPECT_FALSE(std::filesystem::exists(snapFile.parent_path()));

    auto [inp, ewma] = makeWarmEwma("ewma", 0.5, {1.0, 2.0});
    JsonFileStateStore store(snapFile);
    EXPECT_NO_THROW(store.save({ewma}));
    EXPECT_TRUE(std::filesystem::exists(snapFile));
}

TEST(JsonStoreTests, BareFilenameSaveRestoreRoundTrip) {
    // A bare filename has no parent directory to create, and
    // create_directories("") throws. The snapshot goes to the working directory.
    TempDir tmp;
    WorkingDirectory cwd(tmp.path());

    auto [inp, ewma] = makeWarmEwma("ewma", 0.5, {10.0, 20.0});
    JsonFileStateStore store("snap.json");
    ASSERT_NO_THROW(store.save({ewma}));
    EXPECT_TRUE(std::filesystem::exists(tmp.file("snap.json")));

    auto inp2  = Input<double>::make("ewma_inp2", 0.0);
    auto ewma2 = EWMANode::make("ewma", inp2, 0.5);
    EXPECT_TRUE(store.restore({ewma2}));

    EvalContext ctx;
    inp->set(30.0);  ewma->eval(ctx);
    inp2->set(30.0); ewma2->eval(ctx);
    EXPECT_NEAR(get_value<double>(ewma->eval(ctx)),
                get_value<double>(ewma2->eval(ctx)), 1e-9);
}

TEST(JsonStoreTests, RollingStatsSaveRestoreRoundTrip) {
    // Verify a more complex node survives a JSON file round-trip
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");

    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 5);
    EvalContext ctx;
    for (double v : {10.0, 11.0, 12.0, 13.0, 14.0}) {
        inp->set(v); stats->eval(ctx);
    }

    JsonFileStateStore store1(snapFile);
    store1.save({stats});

    auto inp2   = Input<double>::make("x2", 0.0);
    auto stats2 = RollingStats::make("stats", inp2, 5);
    JsonFileStateStore store2(snapFile);
    EXPECT_TRUE(store2.restore({stats2}));

    inp->set(15.0);  stats->eval(ctx);
    inp2->set(15.0); stats2->eval(ctx);
    EXPECT_NEAR(stats->mean(),   stats2->mean(),   1e-9);
    EXPECT_NEAR(stats->stddev(), stats2->stddev(), 1e-9);
}

// A RollingStats snapshot holds the samples and the stats, and not the front and
// back the node splits its window into: restoreState() puts every sample in the
// back, with the snapshot's stats. The stats restore as saved and are read until
// the node next takes a sample. A full window flips at that sample, which builds
// the front from the samples and empties the back, so from then on the stats are
// the window's. This snapshot, written by hand, holds a window of 100 zeros with
// a mean and an M2 that are not 0.
TEST(JsonStoreTests, RollingStatsRestoresASnapshotWithoutTheFrontAndBack) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        std::ofstream out(snapFile);
        out << R"({"version": 1, "saved_at": "2026-12-05T00:00:00Z", "nodes": {"stats": {"buf": [)";
        for (int i = 0; i < 100; ++i) out << (i == 0 ? "" : ", ") << "0.0";
        out << R"(], "mean": -1.0733601507606494e-19, "M2": 1.1637394073140646e-38, )"
            << R"("prevMean": 6.9999999999999899e-05, "prevStddev": 0.00069999999999999956, "count": 100}}})";
    }

    auto inp   = Input<double>::make("x", 0.0, std::make_shared<AlwaysChangedPolicy>());
    auto stats = RollingStats::make("stats", inp, 100);
    JsonFileStateStore store(snapFile);
    ASSERT_TRUE(store.restore({stats}));
    EXPECT_EQ(stats->mean(),  -1.0733601507606494e-19);
    EXPECT_EQ(stats->count(), 100u);

    EvalContext ctx;
    inp->set(0.0);
    stats->eval(ctx);
    EXPECT_EQ(stats->mean(),     0.0);
    EXPECT_EQ(stats->variance(), 0.0);
}

// A RollingStats restored from a snapshot of fewer samples than its window
// continues from the snapshot's stats, which its back takes. This snapshot,
// written by hand, holds the samples 1, 2 and 3 with the mean 2 and an M2 of 2.5,
// where the samples' own M2 is 2, so the next sample shows which the back holds:
// Welford's update with 6 takes the M2 from 2.5 to 14.5, and from 2 to 14. Every
// value is exact. The snapshot is restored into a fresh node and into one whose
// window has turned over, whose front the restore must empty.
TEST(JsonStoreTests, RollingStatsRestoredBeforeItsWindowFillsContinuesItsStats) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        std::ofstream out(snapFile);
        out << R"({"version": 1, "saved_at": "2026-12-09T00:00:00Z", "nodes": {"stats": )"
            << R"({"buf": [1.0, 2.0, 3.0], "mean": 2.0, "M2": 2.5, "prevMean": 1.5, )"
            << R"("prevStddev": 0.7071067811865476, "count": 3}}})";
    }

    for (const int taken : {0, 20}) {
        auto inp   = Input<double>::make("x", 0.0);
        auto stats = RollingStats::make("stats", inp, 8);
        EvalContext ctx;
        for (int k = 1; k <= taken; ++k) { inp->set(100.0 + k); stats->eval(ctx); }
        JsonFileStateStore store(snapFile);
        ASSERT_TRUE(store.restore({stats})) << "after " << taken << " samples";

        inp->set(6.0);
        stats->eval(ctx);
        EXPECT_EQ(stats->count(),    4u)         << "after " << taken << " samples";
        EXPECT_EQ(stats->mean(),     3.0)        << "after " << taken << " samples";
        EXPECT_EQ(stats->variance(), 14.5 / 3.0) << "after " << taken << " samples";
    }
}

// A RollingStats snapshot holds six keys and no others, so a snapshot any
// version since v1.4.0 saves restores in any other.
TEST(JsonStoreTests, RollingStatsSnapshotHoldsItsSixKeys) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");

    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 4);
    EvalContext ctx;
    for (double v : {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}) { inp->set(v); stats->eval(ctx); }
    JsonFileStateStore(snapFile).save({stats});

    std::ifstream in(snapFile);
    const nlohmann::json snapshot = nlohmann::json::parse(in);
    std::set<std::string> keys;
    for (const auto& [key, value] : snapshot.at("nodes").at("stats").items()) keys.insert(key);
    EXPECT_EQ(keys, (std::set<std::string>{"buf", "mean", "M2", "prevMean", "prevStddev", "count"}));
}

// A RollingSumNode snapshot whose sum carries the rounding of samples that have
// left the window, as v1.4.0 saved one, restores: the sum restores as saved and
// is read until the node next takes a sample, and from then on it is the
// window's. This snapshot, written by hand, is what v1.4.0 saves at a window of
// 4 after 0.1, 0.2 and four zeros.
TEST(JsonStoreTests, RollingSumRestoresASnapshotWhoseSumCarriesAResidue) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");
    {
        std::ofstream out(snapFile);
        out << R"({"version": 1, "saved_at": "2026-12-08T00:00:00Z", "nodes": {"sum": )"
            << R"({"buf": [0.0, 0.0, 0.0, 0.0], "sum": 2.7755575615628914e-17, "sinceRecompute": 2}}})";
    }

    auto inp = Input<double>::make("x", 0.0, std::make_shared<AlwaysChangedPolicy>());
    auto sum = RollingSumNode::make("sum", inp, 4);
    JsonFileStateStore store(snapFile);
    ASSERT_TRUE(store.restore({sum}));
    EXPECT_EQ(sum->sum(),    2.7755575615628914e-17);
    EXPECT_EQ(sum->filled(), 4u);

    EvalContext ctx;
    inp->set(0.0);
    sum->eval(ctx);
    EXPECT_EQ(sum->sum(), 0.0);
}

// A RollingSumNode snapshot holds three keys and no others, so a snapshot any
// version since v1.4.0 saves restores in any other.
TEST(JsonStoreTests, RollingSumSnapshotHoldsItsThreeKeys) {
    TempDir tmp;
    auto snapFile = tmp.file("snap.json");

    auto inp = Input<double>::make("x", 0.0);
    auto sum = RollingSumNode::make("sum", inp, 4);
    EvalContext ctx;
    for (double v : {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}) { inp->set(v); sum->eval(ctx); }
    JsonFileStateStore(snapFile).save({sum});

    std::ifstream in(snapFile);
    const nlohmann::json snapshot = nlohmann::json::parse(in);
    std::set<std::string> keys;
    for (const auto& [key, value] : snapshot.at("nodes").at("sum").items()) keys.insert(key);
    EXPECT_EQ(keys, (std::set<std::string>{"buf", "sum", "sinceRecompute"}));
}

static nlohmann::json snapshot(const std::filesystem::path& path,
                               const std::shared_ptr<IStatefulNode>& node) {
    JsonFileStateStore(path).save({node});
    std::ifstream in(path);
    return nlohmann::json::parse(in).at("nodes").at("node");
}

static void checkMinMaxRestore(std::size_t before, std::size_t after) {
    using Range = std::pair<double, double>;
    using Sample = double (*)(int);
    const Sample samples[] = {
        [](int k) -> double { return k; }, [](int k) -> double { return -k; },
        [](int k) { return std::fmod(k * ((std::sqrt(5.0) - 1.0) / 2.0), 1.0); }
    };
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto sample : samples) {
        for (const int count : {3, 20, 200}) {
            SCOPED_TRACE(::testing::Message() << before << " -> " << after << " after " << count);
            auto input = Input<double>::make("x", 0.0);
            auto saved = RollingMinMaxNode::make("node", input, before);
            auto full = RollingMinMaxNode::make("full", input, after);
            auto twin = RollingMinMaxNode::make("node", input, after);
            const int covered = std::min(count, std::max(static_cast<int>(before), 1));
            EvalContext ctx;
            for (int k = 1; k <= count; ++k) {
                input->set(sample(k));
                saved->eval(ctx);
                full->eval(ctx);
                if (before >= after || k > count - covered) twin->eval(ctx);
            }
            auto restored = RollingMinMaxNode::make("node", input, after);
            JsonFileStateStore store(path);
            store.save({saved});
            ASSERT_TRUE(store.restore({restored}));
            ASSERT_EQ(restored->filled(), twin->filled());
            ASSERT_EQ(snapshot(path, restored), snapshot(path, twin));
            for (int k = count + 1; k <= count + 80; ++k) {
                input->set(sample(k));
                const auto actual = get_value<Range>(restored->eval(ctx));
                ASSERT_EQ(actual, get_value<Range>(twin->eval(ctx)));
                ASSERT_EQ(restored->filled(), twin->filled());
                const auto fullRange = get_value<Range>(full->eval(ctx));
                if (restored->filled() == after) {
                    ASSERT_EQ(actual, fullRange);
                }
            }
        }
    }
}

TEST(JsonStoreTests, RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn) {
    for (const auto wide : {5u, 8u, 64u})
        for (const auto narrow : {0u, 1u, 4u}) checkMinMaxRestore(wide, narrow);
}

TEST(JsonStoreTests, RollingMinMaxFillsOnFromASnapshotOfASmallerWindow) {
    for (const auto narrow : {0u, 1u, 4u})
        for (const auto wide : {5u, 8u, 64u}) checkMinMaxRestore(narrow, wide);
}

TEST(JsonStoreTests, RollingMinMaxContinuesFromASnapshotOfItsOwnWindow) {
    for (const auto window : {0u, 1u, 4u, 8u, 64u}) checkMinMaxRestore(window, window);
}

TEST(JsonStoreTests, RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto input = Input<double>::make("x", 0.0);
    auto saved = RollingMinMaxNode::make("node", input, 4);
    EvalContext ctx;
    for (int k = 1; k <= 20; ++k) { input->set(k); saved->eval(ctx); }
    const nlohmann::json expected = {{"tick", 4}, {"minDeq.values", {17,18,19,20}},
        {"minDeq.ticks", {0,1,2,3}}, {"maxDeq.values", {20}}, {"maxDeq.ticks", {3}}};
    EXPECT_EQ(snapshot(path, saved), expected);

    auto legacy = expected;
    legacy["tick"] = 20;
    legacy["minDeq.ticks"] = {16,17,18,19};
    legacy["maxDeq.ticks"] = {19};
    {
        std::ofstream out(path);
        out << nlohmann::json{{"version", 1}, {"nodes", {{"node", legacy}}}};
    }
    auto restored = RollingMinMaxNode::make("node", input, 4);
    ASSERT_TRUE(JsonFileStateStore(path).restore({restored}));
    EXPECT_EQ(restored->filled(), 4u);
    EXPECT_EQ(snapshot(path, restored), expected);
    using Range = std::pair<double, double>;
    for (int k = 21; k <= 30; ++k) {
        input->set(k);
        EXPECT_EQ(get_value<Range>(restored->eval(ctx)), get_value<Range>(saved->eval(ctx)));
    }

    auto partial = RollingMinMaxNode::make("node", input, 8);
    for (const int x : {3, 1, 2}) { input->set(x); partial->eval(ctx); }
    const nlohmann::json young = {{"tick", 3}, {"minDeq.values", {1,2}}, {"minDeq.ticks", {1,2}},
        {"maxDeq.values", {3,2}}, {"maxDeq.ticks", {0,2}}};
    EXPECT_EQ(snapshot(path, partial), young);
}

template<typename Make>
static void checkMissingKeys(Make make) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto input = Input<double>::make("x", 0.0);
    auto saved = make(input);
    EvalContext ctx;
    for (const double x : {6.0, 7.0, 8.0, 1000.0}) { input->set(x); saved->eval(ctx); }
    const auto state = snapshot(path, saved);
    for (const auto& key : state.items()) {
        SCOPED_TRACE(key.key());
        auto damaged = state;
        damaged.erase(key.key());
        auto node = make(input);
        auto twin = make(input);
        for (int k = 1; k <= 3; ++k) {
            input->set(k);
            node->eval(ctx);
            twin->eval(ctx);
        }
        {
            std::ofstream out(path);
            out << nlohmann::json{{"version", 1}, {"nodes", {{"node", damaged}}}};
        }
        try {
            JsonFileStateStore(path).restore({node});
            FAIL() << "accepted a snapshot missing " << key.key();
        } catch (const std::runtime_error& e) {
            EXPECT_NE(std::string(e.what()).find(key.key()), std::string::npos) << e.what();
        }
        ASSERT_EQ(snapshot(path, node), snapshot(path, twin));
        for (int k = 4; k <= 12; ++k) {
            input->set(k);
            node->eval(ctx);
            twin->eval(ctx);
            ASSERT_EQ(snapshot(path, node), snapshot(path, twin));
        }
    }
}

TEST(JsonStoreTests, RollingStatsRefusesASnapshotThatLacksAKey) {
    checkMissingKeys([](const auto& in) { return RollingStats::make("node", in, 4); });
}

TEST(JsonStoreTests, DelayNodeRefusesASnapshotThatLacksAKey) {
    checkMissingKeys([](const auto& in) { return DelayNode<double>::make("node", in, 4); });
}

TEST(JsonStoreTests, RollingMinMaxRefusesASnapshotThatLacksAKey) {
    checkMissingKeys([](const auto& in) { return RollingMinMaxNode::make("node", in, 4); });
}

TEST(JsonStoreTests, OutlierGateRefusesASnapshotThatLacksAKey) {
    checkMissingKeys([](const auto& in) { return OutlierGateNode::make("node", in, 4, 3.0); });
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
