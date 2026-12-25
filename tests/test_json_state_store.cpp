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

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <vector>

using namespace dag;
using namespace dag::ts;

// ─────────────────────────────────────────────────────────────────────────────
// Helper: temp directory scoped to a test
// ─────────────────────────────────────────────────────────────────────────────
class TempDir {
public:
    TempDir() {
        std::string pattern = (std::filesystem::temp_directory_path()
                             / "flywheel_test_XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "mkdtemp");
        }
        dir_ = pattern;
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

TEST(JsonStoreTests, RestoresNonfiniteScalarAndWindowSamples) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("snap.json"));
    EvalContext ctx;
    const double inf = std::numeric_limits<double>::infinity();
    for (double sample : {inf, -inf, std::numeric_limits<double>::quiet_NaN()}) {
        auto in = Input<double>::make("x", 1.0);
        auto ewma = EWMANode::make("ewma", in, 0.5);
        auto window = WindowNode<double>::make("window", in, 4);
        ewma->eval(ctx);
        window->eval(ctx);
        in->set(sample);
        ewma->eval(ctx);
        window->eval(ctx);
        store.save({ewma, window});

        auto fresh = Input<double>::make("x", 0.0);
        auto average = EWMANode::make("ewma", fresh, 0.5);
        auto restored = WindowNode<double>::make("window", fresh, 4);
        ASSERT_TRUE(store.restore({average, restored}));
        ASSERT_EQ(restored->window().size(), 2u);
        EXPECT_EQ(restored->window().front(), 1.0);
        for (double x : {get_value<double>(average->eval(ctx)), restored->window().back()}) {
            if (std::isnan(sample)) { EXPECT_TRUE(std::isnan(x)); }
            else { EXPECT_EQ(x, sample); }
        }
    }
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

TEST(JsonStoreTests, WrappedVersionIsRejectedBeforeRestoringNodes) {
    TempDir tmp;
    const auto snapFile = tmp.file("snap.json");
    const auto beforeFile = tmp.file("before.json");
    const auto afterFile = tmp.file("after.json");
    auto sourceInput = Input<double>::make("source", 0.0);
    auto source = EWMANode::make("ewma", sourceInput, 0.5);
    auto targetInput = Input<double>::make("target", 0.0);
    auto target = EWMANode::make("ewma", targetInput, 0.5);
    EvalContext ctx;
    for (const double value : {1.0, 2.0, 3.0}) {
        sourceInput->set(value);
        source->eval(ctx);
    }
    for (const double value : {7.0, 8.0, 9.0}) {
        targetInput->set(value);
        target->eval(ctx);
    }
    JsonFileStateStore(snapFile).save({source});

    nlohmann::json envelope;
    {
        std::ifstream in(snapFile);
        ASSERT_TRUE(in.is_open());
        in >> envelope;
    }
    envelope["version"] = 4294967297ULL;
    {
        std::ofstream out(snapFile);
        ASSERT_TRUE(out.is_open());
        out << envelope;
        ASSERT_TRUE(out.good());
    }

    JsonFileStateStore(beforeFile).save({target});
    try {
        JsonFileStateStore(snapFile).restore({target});
        FAIL() << "accepted a version that narrows to 1";
    } catch (const std::runtime_error& e) {
        EXPECT_NE(std::string(e.what()).find("unsupported snapshot version 4294967297"),
                  std::string::npos) << e.what();
    }
    JsonFileStateStore(afterFile).save({target});

    nlohmann::json before;
    nlohmann::json after;
    {
        std::ifstream in(beforeFile);
        in >> before;
    }
    {
        std::ifstream in(afterFile);
        in >> after;
    }
    EXPECT_EQ(after.at("nodes").at("ewma"), before.at("nodes").at("ewma"));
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
    for (double v : {10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0}) {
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
    EXPECT_EQ(stats->mean(),   stats2->mean());
    EXPECT_EQ(stats->stddev(), stats2->stddev());
}

// A legacy RollingStats snapshot has no front size, so restoreState() puts every
// sample in the back with the snapshot's stats. This snapshot, written by hand,
// holds a window of 100 zeros with a mean and an M2 that are not 0.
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

// A RollingStats snapshot holds seven keys and no others.
TEST(JsonStoreTests, RollingStatsSnapshotHoldsItsSevenKeys) {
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
    EXPECT_EQ(keys, (std::set<std::string>{
        "buf", "mean", "M2", "prevMean", "prevStddev", "count", "frontSize"}));
}

TEST(JsonStoreTests, RollingStatsRefusesAFrontLargerThanItsSamples) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    {
        std::ofstream out(path);
        out << R"({"version": 1, "saved_at": "2026-12-18T00:00:00Z", "nodes": {"stats": )"
            << R"({"buf": [1.0, 2.0], "mean": 1.5, "M2": 0.5, "prevMean": 1.0, )"
            << R"("prevStddev": 1.0, "count": 2, "frontSize": 3}}})";
    }

    auto inp   = Input<double>::make("x", 0.0);
    auto stats = RollingStats::make("stats", inp, 4);
    EXPECT_THROW(JsonFileStateStore(path).restore({stats}), std::runtime_error);
    EXPECT_EQ(stats->count(), 0u);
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

namespace {
// Give the node the same bag alone before the store can put it back.
void expectRefusedAlone(const StatefulNodePtr& node, nlohmann::json state, bool complete) {
    const auto name = std::dynamic_pointer_cast<INode>(node)->name();
    dag::detail::JsonNodeState bag(state, "node '" + name + "'", complete);
    EXPECT_THROW(node->restoreState(bag), std::runtime_error);
}
} // namespace

template<typename Make>
static void checkMissingKeys(Make make, const std::set<std::string>& optionalKeys = {}) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto input = Input<double>::make("x", 0.0);
    auto saved = make(input);
    EvalContext ctx;
    for (const double x : {6.0, 7.0, 8.0, 1000.0}) { input->set(x); saved->eval(ctx); }
    const auto state = snapshot(path, saved);
    for (const auto& key : state.items()) {
        if (optionalKeys.contains(key.key())) continue;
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
            out << nlohmann::json{{"version", 1}, {"revision", 1}, {"nodes", {{"node", damaged}}}};
        }
        expectRefusedAlone(node, damaged, true);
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
    checkMissingKeys([](const auto& in) { return RollingStats::make("node", in, 4); }, {"frontSize"});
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

namespace {
using namespace stateful_node_rows;
using Json = nlohmann::json;
using Path = std::filesystem::path;
using Key = Json::json_pointer;

StatefulSubject subject(const StatefulNodeRow& row, const std::string& name = "n") {
    return row.make(name, row.sizes.back());
}

void warm(const StatefulSubject& node, int count) {
    for (int k = 1; k <= count; ++k) node.push(k);
}

Json statesOf(const Path& path, const std::vector<StatefulNodePtr>& nodes) {
    JsonFileStateStore(path).save(nodes);
    std::ifstream in(path);
    return Json::parse(in).at("nodes");
}

TEST(JsonStoreTests, ARefusedRestoreLeavesEveryNodeAsItWas) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("snapshot.json"));
    const auto warmed = [](std::size_t window, int count) {
        auto x = Input<double>::make("x", 0.);
        std::vector<StatefulNodePtr> nodes{EWMANode::make("a", x, 0.5),
            RollingSumNode::make("sum", x, window), EWMANode::make("b", x, 0.25)};
        EvalContext ctx;
        for (int k = 1; k <= count; ++k) {
            x->set(k);
            for (const auto& node : nodes) std::dynamic_pointer_cast<INode>(node)->eval(ctx);
        }
        return nodes;
    };
    store.save(warmed(8, 20));
    const auto nodes = warmed(4, 3);
    const auto path = tmp.file("actual.json");
    const auto before = statesOf(path, nodes);
    try {
        store.restore(nodes);
        FAIL() << "accepted a larger window";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "RollingSumNode 'sum': the snapshot holds 8 samples, more than the window of 4");
    }
    EXPECT_EQ(statesOf(path, nodes), before);
}

TEST(JsonStoreTests, AFileThatCannotBeReadLeavesTheNodesUntouched) {
    TempDir tmp;
    const auto path = tmp.file("snapshot.json");
    JsonFileStateStore store(path);
    auto [x, node] = makeWarmEwma("a", 0.5, {1., 2., 3.});
    EvalContext ctx;
    const auto before = node->eval(ctx);
    for (const auto* file : {"not json", R"({"version":99,"nodes":{}})", R"({"version":1})"}) {
        SCOPED_TRACE(file);
        { std::ofstream out(path); out << file; }
        EXPECT_THROW(store.restore({node}), std::runtime_error);
        EXPECT_FALSE(node->dirty());
        EXPECT_EQ(node->takeRestoreMark(), RestoreMark::None);
        EXPECT_EQ(node->eval(ctx), before);
    }
}

void writeState(const Path& path, const std::string& name, const Json& state, bool complete = true) {
    std::ofstream out(path);
    Json envelope{{"version", 1}, {"nodes", {{name, state}}}};
    if (complete) envelope["revision"] = 1;
    out << envelope;
    out.close();
    ASSERT_TRUE(out.good());
}

Json savedAfter(const Path& path, const StatefulNodeRow& row, int count) {
    const auto node = subject(row);
    warm(node, count);
    return statesOf(path, {node.node}).at("n");
}

std::vector<Key> keysOf(const Json& state, const Key& parent = Key{}) {
    std::vector<Key> keys;
    for (const auto& [name, value] : state.items()) {
        const auto key = parent / name;
        keys.push_back(key);
        if (value.is_object()) {
            const auto children = keysOf(value, key);
            keys.insert(keys.end(), children.begin(), children.end());
        }
    }
    return keys;
}

std::vector<std::string> keysAlong(Key key) {
    std::vector<std::string> names;
    while (!key.empty()) {
        names.push_back(key.back());
        key.pop_back();
    }
    return names;
}

void expectRefused(const Path& path, const StatefulNodeRow& row, const Json& state, const Key& key, bool complete = true) {
    SCOPED_TRACE(row.name + key.to_string() + ": " + state.dump());
    for (int taken : {0, 3}) {
        SCOPED_TRACE(taken);
        auto node = subject(row);
        auto twin = subject(row, "twin");
        warm(node, taken);
        warm(twin, taken);
        // Check the refusal alone and then through the store. A failed
        // put-back can leave the same state; only the error distinguishes it.
        expectRefusedAlone(node.node, state, complete);
        writeState(path, "n", state, complete);
        try {
            JsonFileStateStore(path).restore({node.node});
            FAIL() << "accepted invalid state";
        } catch (const std::runtime_error& e) {
            const std::string message(e.what());
            EXPECT_FALSE(message.contains("threw when put back")) << message;
            EXPECT_TRUE(message.contains("'n'") || message.contains("'n.")) << message;
            for (const auto& name : keysAlong(key)) {
                EXPECT_TRUE(message.contains("'" + name + "'")) << message;
            }
        }
        const auto states = statesOf(path, {node.node, twin.node});
        ASSERT_EQ(states.at("n"), states.at("twin"));
        for (int k = taken + 1; k <= taken + 10; ++k) {
            ASSERT_TRUE(node.same(node.push(k), twin.push(k))) << k;
        }
    }
}

void expectRestores(const Path& path, const StatefulNodeRow& row, const Json& state, const Json& expected, bool complete = true) {
    auto node = subject(row);
    warm(node, 3);
    writeState(path, "n", state, complete);
    ASSERT_TRUE(JsonFileStateStore(path).restore({node.node}));
    EXPECT_EQ(statesOf(path, {node.node}).at("n"), expected);
}

TEST(JsonStoreTests, EveryStatefulNodeRefusesASnapshotThatLacksAKey) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        SCOPED_TRACE(row.name);
        for (int count : {0, 20}) {
            const auto state = savedAfter(path, row, count);
            for (const auto& key : keysOf(state)) {
                auto incomplete = state;
                incomplete.at(key.parent_pointer()).erase(key.back());
                if (key.back() == "frontSize") {
                    auto legacy = incomplete;
                    legacy.at(key.parent_pointer())[key.back()] = 0;
                    expectRestores(path, row, incomplete, legacy, false);
                    continue;
                }
                expectRefused(path, row, incomplete, key);
                // Older snapshots need neither the sampled bit nor the held
                // value, but all state keys they used to write remain required.
                if (key.back() == "sampled") {
                    auto legacy = incomplete;
                    legacy["sampled"] = true;
                    if (row.name == "LatchedDebounceNode" && !legacy.contains("edge"))
                        legacy["standIn"] = true;
                    expectRestores(path, row, incomplete, legacy, false);
                } else if (key.back() == "delta" || key.back() == "delayed" || key.back() == "edge"
                           || key.back() == "deltaExact" || key.back() == "delayedExact") {
                    auto legacy = incomplete;
                    legacy["standIn"] = true;
                    expectRestores(path, row, incomplete, legacy, false);
                } else {
                    expectRefused(path, row, incomplete, key, false);
                }
            }
            expectRestores(path, row, state, state);
            expectRestores(path, row, state, state, false);
        }
    }
}

TEST(JsonStoreTests, AnIntegerNodeTakesBackWhatItSaves) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        if (!row.integral) continue;
        for (auto size : row.sizes) {
            for (int count = 1; count <= 12; ++count) {
                SCOPED_TRACE(::testing::Message() << row.name << " size " << size << " after " << count);
                auto saved = row.make("n", size);
                auto restored = row.make("n", size);
                warm(saved, count);
                const auto before = statesOf(path, {saved.node});
                ASSERT_TRUE(JsonFileStateStore(path).restore({restored.node}));
                ASSERT_EQ(statesOf(path, {restored.node}), before);
                for (int k = count + 1; k <= count + 6; ++k) {
                    ASSERT_TRUE(saved.same(saved.push(k), restored.push(k))) << k;
                }
            }
        }
    }
}

bool roundsAtWindow(const StatefulNodeRow& row) {
    return row.name == "RollingStats" || row.name == "ZScoreNode" || row.name == "OutlierGateNode";
}

void expectSameValue(const StatefulNodeRow& row, const StatefulSubject& node,
                     const ValuePtr& actual, const ValuePtr& expected) {
    ASSERT_TRUE(actual);
    if (roundsAtWindow(row)) {
        const auto a = get_value<double>(actual), b = get_value<double>(expected);
        EXPECT_NEAR(a, b, 3 * 0x1p-50 * std::max({std::abs(a), std::abs(b), 1.}));
    } else {
        EXPECT_TRUE(node.same(actual, expected));
    }
}

TEST(JsonStoreTests, EveryStatefulNodeTakesNoSampleAtAnEvaluationThatBringsItNone) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        for (int count : {1, 3, 20}) {
            SCOPED_TRACE(::testing::Message() << row.name << " after " << count);
            auto saved = subject(row), fresh = subject(row);
            warm(saved, count);
            EvalContext ctx;
            auto node = std::dynamic_pointer_cast<INode>(fresh.node);
            const auto prior = std::dynamic_pointer_cast<INode>(saved.node)->eval(ctx);
            const auto state = statesOf(path, {saved.node});
            ASSERT_TRUE(JsonFileStateStore(path).restore({fresh.node}));
            auto held = node->eval(ctx);
            expectSameValue(row, fresh, held, prior);
            EXPECT_EQ(statesOf(path, {fresh.node}), state);
            expectSameValue(row, fresh, fresh.push(count + 1), saved.push(count + 1));
        }
    }
}

TEST(JsonStoreTests, EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        for (int count : {0, 1, 3, 20}) {
            SCOPED_TRACE(::testing::Message() << row.name << " after " << count);
            auto saved = subject(row);
            warm(saved, count);
            auto snapshot = statesOf(path, {saved.node});
            auto warmTarget = subject(row);
            for (int k = 21; k <= 40; ++k) warmTarget.push(k);
            for (const auto& target : {subject(row), warmTarget, saved}) {
                dag::detail::JsonNodeState state(snapshot.at("n"), "n", true);
                target.node->restoreState(state);
                EXPECT_EQ(statesOf(path, {target.node}), snapshot);
                finishRestore({target.node});
                EXPECT_EQ(statesOf(path, {target.node}), snapshot);
            }
        }
    }
}

static void checkOwnSnapshot(bool finish) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        for (bool pending : {false, true}) {
            SCOPED_TRACE(::testing::Message() << row.name << " sample waiting: " << pending);
            auto saved = subject(row), twin = subject(row);
            warm(saved, 20);
            warm(twin, 20);
            EvalContext ctx;
            auto node = std::dynamic_pointer_cast<INode>(saved.node);
            auto peer = std::dynamic_pointer_cast<INode>(twin.node);
            const auto before = node->eval(ctx);
            auto snapshot = statesOf(path, {saved.node});
            if (pending) {
                for (const auto& root : {node, peer}) {
                    auto leaf = root;
                    while (!leaf->inputs().empty()) leaf = leaf->inputs().front();
                    if (auto d = std::dynamic_pointer_cast<Input<double>>(leaf)) d->set(sample<double>(21));
                    else if (auto b = std::dynamic_pointer_cast<Input<bool>>(leaf)) b->set(sample<bool>(21));
                    else std::dynamic_pointer_cast<Input<std::int64_t>>(leaf)->set(sample<std::int64_t>(21));
                }
            }
            if (finish) {
                ASSERT_TRUE(JsonFileStateStore(path).restore({saved.node}));
            } else {
                dag::detail::JsonNodeState bag(snapshot.at("n"), "n", true);
                saved.node->restoreState(bag);
            }
            EXPECT_EQ(node->dirty(), pending);
            auto held = node->eval(ctx);
            if (!pending) { EXPECT_EQ(held, before); }
            expectSameValue(row, saved, held, peer->eval(ctx));
            const int next = pending ? 22 : 21;
            for (int k = next; k < next + 5; ++k) expectSameValue(row, saved, saved.push(k), twin.push(k));
        }
    }
}

TEST(JsonStoreTests, EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas) { checkOwnSnapshot(true); }
TEST(JsonStoreTests, EveryStatefulNodeGivenBackItsStateAloneIsAsItWas) { checkOwnSnapshot(false); }

using Write = void (*)(INodeState&);

class Writer final : public NodeBase, public IStatefulNode {
public:
    static auto make(const std::string& name, Write write) {
        return std::shared_ptr<Writer>(new Writer(name, write));
    }
    std::string name() const override { return name_; }
    NodeKind kind() const override { return NodeKind::Input; }
    std::vector<NodePtr> inputs() const override { return {}; }
    ValuePtr eval(EvalContext&) override { throw std::logic_error("Writer is only saved"); }
    void restoreState(const INodeState& state) override {
        if (!read) throw std::logic_error("Writer is only saved");
        read(state);
    }
    void saveState(INodeState& state) const override { write_(state); }
    std::function<void(const INodeState&)> read;
private:
    Writer(std::string name, Write write) : name_(std::move(name)), write_(write) {}
    std::string name_;
    Write write_;
};

// Exercise the node's refusal alone, before the in-memory store's rollback.
void expectRefusedAlone(const StatefulNodePtr& node, const StatefulNodePtr& saved) {
    const auto name = std::dynamic_pointer_cast<INode>(node)->name();
    dag::detail::MapNodeState bag("node '" + name + "'");
    saved->saveState(bag);
    EXPECT_THROW(node->restoreState(bag), std::runtime_error);
}

TEST(JsonStoreTests, ASnapshotFileSaysWhetherItsBagsHoldEveryKey) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    JsonFileStateStore store(path);
    auto node = Writer::make("probe", [](INodeState& s) {
        s["number"] = 1.;
        s["boolean"] = false;
        s["count"] = std::size_t{};
        s["vector"] = std::vector<double>{};
        s["unassigned"];
        s.sub("child");
    });
    bool complete = true;
    int restores = 0;
    node->read = [&](const INodeState& s) {
        ++restores;
        EXPECT_EQ(s.holdsEveryKey(), complete);
        EXPECT_EQ(s.sub("child").holdsEveryKey(), complete);
        for (auto k : {"number", "boolean", "count", "vector"}) {
            EXPECT_TRUE(s.contains(k)) << k;
        }
        EXPECT_FALSE(s.contains("missing"));
        EXPECT_FALSE(s.contains("unassigned"));
    };
    auto nodes = statesOf(path, {node});
    { std::ifstream in(path); EXPECT_EQ(Json::parse(in).at("revision"), 1); }
    ASSERT_TRUE(store.restore({node}));
    auto writeRevision = [&](std::string_view revision) {
        std::ofstream out(path);
        out << "{\"version\":1," << revision << "\"nodes\":" << nodes << "}";
    };
    for (auto rev : {"2", "9223372036854775807"}) {
        writeRevision("\"revision\":" + std::string(rev) + ",");
        ASSERT_TRUE(store.restore({node}));
    }
    complete = false;
    writeRevision("");
    ASSERT_TRUE(store.restore({node}));
    dag::detail::JsonNodeState hand(nodes.at("probe"), "probe");
    EXPECT_FALSE(hand.holdsEveryKey());
    EXPECT_FALSE(hand.sub("child").holdsEveryKey());
    for (auto rev : {"\"1\"", "0", "-1", "1.5", "1.0", "9223372036854775808", "18446744073709551616", "true", "null"}) {
        SCOPED_TRACE(rev);
        writeRevision("\"revision\":" + std::string(rev) + ",");
        try {
            store.restore({node});
            FAIL() << "accepted invalid revision";
        } catch (const std::runtime_error& e) {
            EXPECT_TRUE(std::string(e.what()).contains("revision")) << e.what();
        }
    }
    EXPECT_EQ(restores, 4);
}

TEST(InMemoryStoreTests, RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState) {
    InMemoryStateStore store;
    auto saved = Writer::make("threshold", [](INodeState& s) { s["triggered"] = true; });
    store.save({saved});
    auto node = ThresholdNode<double>::make("threshold", firingInput<double>("x"), 3.,
                                            ThresholdNode<double>::Direction::Above);
    expectRefusedAlone(node, saved);
    try {
        store.restore({node});
        FAIL() << "accepted a missing sampled bit";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "INodeState: node 'threshold': key absent: 'sampled'");
    }
    EvalContext ctx;
    EXPECT_FALSE(get_value<bool>(node->eval(ctx)));
}

auto gate() {
    return OutlierGateNode::make("gate", firingInput<double>("x"), 3, 1.0);
}

Json savedGate(const Path& path) {
    auto in = firingInput<double>("x");
    auto node = OutlierGateNode::make("gate", in, 3, 1.0);
    EvalContext ctx;
    for (double x : {1., 2., 3.}) { in->set(x); node->eval(ctx); }
    return statesOf(path, {node}).at("gate");
}

void expectGateError(IStateStore& store, const std::string& error) {
    try {
        store.restore({gate()});
        FAIL() << "accepted invalid state";
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(error, e.what());
    }
}

void expectGateRefusedWith(const Path& path, const Json& state, const std::string& error) {
    writeState(path, "gate", state);
    JsonFileStateStore store(path);
    expectGateError(store, error);
}

void expectGateRefusedWith(Write write, const std::string& error) {
    InMemoryStateStore store;
    store.save({Writer::make("gate", write)});
    expectGateError(store, error);
}

TEST(JsonStoreTests, AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto state = savedGate(path);
    state.at("zscore").at("stats").erase("count");
    expectGateRefusedWith(path, state,
        "INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key absent: 'count'");
    state.at("zscore").erase("stats");
    expectGateRefusedWith(path, state, "INodeState: node 'gate', sub-bag 'zscore': sub-bag absent: 'stats'");
}

TEST(InMemoryStoreTests, AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn) {
    expectGateRefusedWith([](INodeState& s) {
        s["lastWasOutlier"] = false;
        s.sub("zscore").sub("stats");
    }, "INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key absent: 'buf'");
    expectGateRefusedWith([](INodeState& s) { s["lastWasOutlier"] = false; },
        "INodeState: node 'gate': sub-bag absent: 'zscore'");
}

std::vector<Json> wrongValues(const Json& value, bool integral) {
    if (value.is_number_integer()) {
        return {"text", true, nullptr, -1, -1.0, 2.5, 0x1p64};
    }
    if (value.is_boolean()) return {1, "text", nullptr};
    if (value.is_array()) {
        std::vector<Json> alternatives{"text", 1, Json::object()};
        std::vector<Json> elements{"text", true, nullptr};
        if (integral) {
            elements.emplace_back(2.5);
            elements.emplace_back(1e30);
        }
        for (const auto& element : elements) {
            auto array = value;
            if (array.empty()) array.push_back(element);
            else array.back() = element;
            alternatives.push_back(std::move(array));
        }
        return alternatives;
    }
    std::vector<Json> alternatives{"text", true, nullptr, Json::array(), Json::object()};
    if (integral) {
        alternatives.emplace_back(2.5);
        alternatives.emplace_back(1e30);
    }
    return alternatives;
}

TEST(JsonStoreTests, EveryStatefulNodeRefusesAValueOfAnotherType) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        SCOPED_TRACE(row.name);
        for (int count : {0, 20}) {
            const auto state = savedAfter(path, row, count);
            for (const auto& key : keysOf(state)) {
                const auto& value = state.at(key);
                if (value.is_object()) continue;
                auto changed = state;
                for (const auto& other : wrongValues(value, row.integral)) {
                    changed.at(key) = other;
                    expectRefused(path, row, changed, key);
                }
                if (value.is_number_integer()) {
                    changed.at(key) = value.get<double>();
                    expectRestores(path, row, changed, state);
                }
            }
        }
    }
}

template<typename T>
void checkIntegerBounds(const Path& path) {
    using Limits = std::numeric_limits<T>;
    for (T end : {Limits::lowest(), Limits::max()}) {
        auto in = firingInput<T>("x");
        auto node = DeltaNode<T>::make("n", in);
        writeState(path, "n", {{"prev", static_cast<double>(end)}, {"hasPrev", true}}, false);
        ASSERT_TRUE(JsonFileStateStore(path).restore({node}));
        in->set(end);
        EvalContext ctx;
        EXPECT_EQ(get_value<T>(node->eval(ctx)), T{});
    }
    const double low = static_cast<double>(Limits::lowest());
    const double high = static_cast<double>(Limits::max());
    const double inf = std::numeric_limits<double>::infinity();
    for (double outside : {std::min(low - 1.0, std::nextafter(low, -inf)),
                           std::max(high + 1.0, std::nextafter(high, inf))}) {
        auto node = DeltaNode<T>::make("n", firingInput<T>("x"));
        writeState(path, "n", {{"prev", outside}, {"hasPrev", true}}, false);
        EXPECT_THROW(JsonFileStateStore(path).restore({node}), std::runtime_error) << outside;
    }
}

TEST(JsonStoreTests, AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    checkIntegerBounds<int>(path);
    checkIntegerBounds<unsigned>(path);
    checkIntegerBounds<std::int64_t>(path);
    checkIntegerBounds<std::uint64_t>(path);
}

template<typename T>
void checkExactIntegerSnapshots(IStateStore& store, T sample) {
    auto input = Input<T>::make("input", T{});
    auto window = WindowNode<T>::make("window", input, 2);
    auto delay = DelayNode<T>::make("delay", input, 1);
    auto delta = DeltaNode<T>::make("delta", input);
    EvalContext ctx;
    window->eval(ctx);
    delay->eval(ctx);
    delta->eval(ctx);
    input->set(sample);
    window->eval(ctx);
    delay->eval(ctx);
    delta->eval(ctx);
    store.save({window, delay, delta});

    auto fresh = Input<T>::make("fresh", sample);
    auto restoredWindow = WindowNode<T>::make("window", fresh, 2);
    auto restoredDelay = DelayNode<T>::make("delay", fresh, 1);
    auto restoredDelta = DeltaNode<T>::make("delta", fresh);
    ASSERT_TRUE(store.restore({restoredWindow, restoredDelay, restoredDelta}));
    EXPECT_EQ(restoredWindow->window().back(), sample);
    EXPECT_EQ(get_value<T>(restoredDelta->eval(ctx)), sample);
    fresh->set(static_cast<T>(sample + 1));
    input->set(static_cast<T>(sample + 1));
    EXPECT_EQ(get_value<T>(restoredDelay->eval(ctx)), sample);
    EXPECT_EQ(get_value<T>(restoredDelta->eval(ctx)), T{1});
    EXPECT_EQ(get_value<T>(delta->eval(ctx)), T{1});
}

TEST(JsonStoreTests, IntegralSnapshotsKeepValuesBeyondDoublePrecisionInBothStores) {
    TempDir tmp;
    InMemoryStateStore memory;
    JsonFileStateStore json(tmp.file("snap.json"));
    for (IStateStore* store : {static_cast<IStateStore*>(&memory), static_cast<IStateStore*>(&json)}) {
        checkExactIntegerSnapshots(*store, std::int64_t{9007199254740993LL});
        checkExactIntegerSnapshots(*store, std::int64_t{-9007199254740993LL});
        checkExactIntegerSnapshots(*store, std::uint64_t{0x8000000000000001ULL});
    }
}

TEST(JsonStoreTests, IntegralBuffersPreserveEndpointsAndRateLimiterPreservesItsEmission) {
    TempDir tmp;
    for (bool file : {false, true}) {
        InMemoryStateStore memory;
        JsonFileStateStore json(tmp.file("snap.json"));
        IStateStore& store = file ? static_cast<IStateStore&>(json) : static_cast<IStateStore&>(memory);
        auto input = Input<std::int64_t>::make("x", 0);
        auto window = WindowNode<std::int64_t>::make("window", input, 2);
        auto delay = DelayNode<std::int64_t>::make("delay", input, 2);
        auto rate = RateLimiterNode<std::int64_t>::make("rate", input, 2);
        EvalContext ctx;
        input->set(std::numeric_limits<std::int64_t>::min());
        window->eval(ctx); delay->eval(ctx);
        input->set(std::numeric_limits<std::int64_t>::max());
        window->eval(ctx); delay->eval(ctx); rate->eval(ctx);
        store.save({window, delay, rate});

        auto fresh = Input<std::int64_t>::make("fresh", 0);
        auto w = WindowNode<std::int64_t>::make("window", fresh, 2);
        auto d = DelayNode<std::int64_t>::make("delay", fresh, 2);
        auto r = RateLimiterNode<std::int64_t>::make("rate", fresh, 2);
        ASSERT_TRUE(store.restore({w, d, r}));
        EXPECT_EQ(w->window().front(), std::numeric_limits<std::int64_t>::min());
        EXPECT_EQ(w->window().back(), std::numeric_limits<std::int64_t>::max());
        EXPECT_EQ(get_value<std::int64_t>(r->eval(ctx)), std::numeric_limits<std::int64_t>::max());
        fresh->set(std::numeric_limits<std::int64_t>::max() - 1);
        EXPECT_EQ(get_value<std::int64_t>(d->eval(ctx)), std::numeric_limits<std::int64_t>::min());
        EXPECT_EQ(get_value<std::int64_t>(r->eval(ctx)), std::numeric_limits<std::int64_t>::max());
    }
}

TEST(JsonStoreTests, WarmIntegralDelayRestoresItsPublishedValue) {
    TempDir tmp;
    for (bool file : {false, true}) {
        InMemoryStateStore memory;
        JsonFileStateStore json(tmp.file("snap.json"));
        IStateStore& store = file ? static_cast<IStateStore&>(json) : static_cast<IStateStore&>(memory);
        constexpr std::int64_t sample = 9007199254740993LL;
        auto input = Input<std::int64_t>::make("x", sample);
        auto delay = DelayNode<std::int64_t>::make("n", input, 1);
        EvalContext ctx;
        delay->eval(ctx);
        input->set(sample + 1);
        EXPECT_EQ(get_value<std::int64_t>(delay->eval(ctx)), sample);
        store.save({delay});
        auto fresh = Input<std::int64_t>::make("fresh", sample + 1);
        auto restored = DelayNode<std::int64_t>::make("n", fresh, 1);
        ASSERT_TRUE(store.restore({restored}));
        EXPECT_EQ(get_value<std::int64_t>(restored->eval(ctx)), sample);
        fresh->set(sample + 2);
        EXPECT_EQ(get_value<std::int64_t>(restored->eval(ctx)), sample + 1);
    }
}

TEST(JsonStoreTests, IntegralNodesRefuseMalformedExactValuesAndAcceptLegacyValues) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto input = Input<std::int64_t>::make("x", 0);
    auto node = DeltaNode<std::int64_t>::make("n", input);
    for (const Json& bad : {Json::array({1}), Json::array({-1, 0}),
                            Json::array({0, 0x1p32}), Json::array({0.5, 0}),
                            Json::array({0, 0, 0, 0})}) {
        writeState(path, "n", {{"prevExact", bad}, {"hasPrev", true}}, false);
        EXPECT_THROW(JsonFileStateStore(path).restore({node}), std::runtime_error);
    }
    writeState(path, "n", {{"prev", 42.0}, {"hasPrev", true}, {"delta", 3.0}}, false);
    ASSERT_TRUE(JsonFileStateStore(path).restore({node}));
    EvalContext ctx;
    EXPECT_EQ(get_value<std::int64_t>(node->eval(ctx)), 3);
    input->set(43);
    EXPECT_EQ(get_value<std::int64_t>(node->eval(ctx)), 1);
}

TEST(InMemoryStoreTests, IntegralStateRestoresFromABagWithoutPresenceQueries) {
    class LegacyBag final : public INodeState {
    public:
        explicit LegacyBag(INodeState& inner) : inner_(inner) {}
        Value& operator[](std::string_view key) override { return inner_[key]; }
        const Value& operator[](std::string_view key) const override { return std::as_const(inner_)[key]; }
        INodeState& sub(std::string_view key) override { return inner_.sub(key); }
        const INodeState& sub(std::string_view key) const override { return std::as_const(inner_).sub(key); }
    private:
        INodeState& inner_;
    };

    constexpr std::int64_t sample = 9007199254740993LL;
    auto input = Input<std::int64_t>::make("x", sample);
    auto window = WindowNode<std::int64_t>::make("window", input, 1);
    auto delta = DeltaNode<std::int64_t>::make("delta", input);
    EvalContext ctx;
    window->eval(ctx);
    delta->eval(ctx);
    dag::detail::MapNodeState windowState("window"), deltaState("delta");
    LegacyBag windowBag(windowState), deltaBag(deltaState);
    window->saveState(windowBag);
    delta->saveState(deltaBag);
    auto fresh = Input<std::int64_t>::make("fresh", sample);
    auto w = WindowNode<std::int64_t>::make("window", fresh, 1);
    auto d = DeltaNode<std::int64_t>::make("delta", fresh);
    w->restoreState(windowBag);
    d->restoreState(deltaBag);
    finishRestore({w, d});
    EXPECT_EQ(w->window().front(), sample);
    fresh->set(sample + 1);
    EXPECT_EQ(get_value<std::int64_t>(d->eval(ctx)), 1);

    dag::detail::MapNodeState legacyState("legacy");
    LegacyBag legacyBag(legacyState);
    legacyBag["buf"] = std::vector<double>{-3.0, 0.0, 42.0};
    auto legacyWindow = WindowNode<std::int64_t>::make("legacy", fresh, 3);
    legacyWindow->restoreState(legacyBag);
    ASSERT_EQ(legacyWindow->window().size(), 3U);
    EXPECT_EQ(legacyWindow->window()[0], -3);
    EXPECT_EQ(legacyWindow->window()[1], 0);
    EXPECT_EQ(legacyWindow->window()[2], 42);
    legacyBag["buf"] = std::vector<double>{1.5};
    EXPECT_THROW(legacyWindow->restoreState(legacyBag), std::runtime_error);
    EXPECT_EQ(legacyWindow->window().size(), 3U);
}

TEST(JsonStoreTests, ExactIntegerBuffersKeepUnsignedMaximumAndRejectAmbiguousSnapshots) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto input = Input<std::uint64_t>::make("x", std::numeric_limits<std::uint64_t>::max());
    auto window = WindowNode<std::uint64_t>::make("n", input, 1);
    auto delay = DelayNode<std::uint64_t>::make("d", input, 1);
    EvalContext ctx;
    window->eval(ctx);
    delay->eval(ctx);
    JsonFileStateStore store(path);
    store.save({window, delay});
    auto fresh = Input<std::uint64_t>::make("fresh", 0);
    auto restoredWindow = WindowNode<std::uint64_t>::make("n", fresh, 1);
    auto restoredDelay = DelayNode<std::uint64_t>::make("d", fresh, 1);
    ASSERT_TRUE(store.restore({restoredWindow, restoredDelay}));
    EXPECT_EQ(restoredWindow->window().front(), std::numeric_limits<std::uint64_t>::max());
    fresh->set(1);
    EXPECT_EQ(get_value<std::uint64_t>(restoredDelay->eval(ctx)), std::numeric_limits<std::uint64_t>::max());

    writeState(path, "n", {{"buf", {42.0}}}, false);
    ASSERT_TRUE(store.restore({restoredWindow}));
    EXPECT_EQ(restoredWindow->window().front(), 42u);
    writeState(path, "n", {{"buf", {42.0}}, {"bufExact", {42.0, 0.0}}}, false);
    EXPECT_THROW(store.restore({restoredWindow}), std::runtime_error);
    EXPECT_EQ(restoredWindow->window().front(), 42u);

    auto small = WindowNode<std::int8_t>::make("n", Input<std::int8_t>::make("s", 0), 1);
    writeState(path, "n", {{"bufExact", {256.0, 0.0}}}, false);
    EXPECT_THROW(store.restore({small}), std::runtime_error);
}

TEST(JsonStoreTests, ATypeErrorNamesTheNodeAndTheSubBagsItIsIn) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto state = savedGate(path);
    state.at("zscore").at("stats").at("mean") = "text";
    expectGateRefusedWith(path, state,
        "INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key 'mean' holds a string, where a number is read");
    state.at("zscore").at("stats") = false;
    expectGateRefusedWith(path, state,
        "INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats' holds false, where an object is read");
}

void expectWrongType(const StatefulNodePtr& node, const std::string& key, Write write) {
    const auto name = std::dynamic_pointer_cast<INode>(node)->name();
    InMemoryStateStore store;
    auto saved = Writer::make(name, write);
    store.save({saved});
    expectRefusedAlone(node, saved);
    try {
        store.restore({node});
        FAIL() << "accepted invalid " << key;
    } catch (const std::runtime_error& e) {
        EXPECT_TRUE(std::string(e.what()).starts_with("INodeState: node '" + name + "': key '" + key + "' holds "))
            << e.what();
    }
}

TEST(InMemoryStoreTests, RefusesAKeyOfAnotherType) {
    EvalContext ctx;
    for (bool wrongAverage : {true, false}) {
        auto [in, node] = makeWarmEwma("ewma", 0.5, {1, 2, 3});
        auto [other, twin] = makeWarmEwma("twin", 0.5, {1, 2, 3});
        if (wrongAverage) {
            expectWrongType(node, "ewma", [](INodeState& s) { s["ewma"] = false; s["initialized"] = true; });
        } else {
            expectWrongType(node, "initialized", [](INodeState& s) { s["ewma"] = 100.0; s["initialized"] = 1.0; });
        }
        in->set(4.);
        other->set(4.);
        EXPECT_EQ(get_value<double>(node->eval(ctx)), get_value<double>(twin->eval(ctx)));
    }
    auto in = firingInput<bool>("x");
    auto debounce = DebounceCountNode::make("debounce", in, 2);
    expectWrongType(debounce, "count", [](INodeState& s) { s["count"] = 9.0; });
    in->set(true);
    EXPECT_FALSE(get_value<bool>(debounce->eval(ctx)));
    auto window = WindowNode<double>::make("window", firingInput<double>("y"), 3);
    expectWrongType(window, "buf", [](INodeState& s) { s["buf"] = 1.0; });
    EXPECT_TRUE(window->window().empty());
}

TEST(InMemoryStoreTests, ATypeErrorNamesTheNodeAndTheSubBagsItIsIn) {
    expectGateRefusedWith([](INodeState& s) {
        s["lastWasOutlier"] = false;
        s.sub("zscore").sub("stats")["buf"] = 1.0;
    }, "INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key 'buf' holds a value of another type, "
       "where an array of numbers is read");
}

TEST(JsonStoreTests, RollingMinMaxRefusesADequeItCouldNotHaveSaved) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    auto in = firingInput<double>("x");
    auto saved = RollingMinMaxNode::make("mm", in, 4);
    EvalContext ctx;
    for (double x : {10., 20., 15.}) { in->set(x); saved->eval(ctx); }
    const auto state = statesOf(path, {saved}).at("mm");
    using Range = std::pair<double, double>;
    const std::vector<std::pair<std::string, Json>> replacements{
        {"minDeq.values", {10., 15., 16.}}, {"minDeq.ticks", {0, 1, 2}},
        {"maxDeq.values", {20.}}, {"maxDeq.ticks", {1}},
        {"maxDeq.ticks", {-1, 2}}, {"maxDeq.ticks", {0.5, 2}}, {"maxDeq.ticks", {1, 1e30}},
        {"maxDeq.ticks", {1, 3}}, {"minDeq.ticks", {2, 1}}, {"maxDeq.ticks", {1, 1}}
    };
    for (const auto& [key, replacement] : replacements) {
        SCOPED_TRACE(key + ": " + replacement.dump());
        auto node = RollingMinMaxNode::make("mm", in, 4);
        auto twin = RollingMinMaxNode::make("twin", in, 4);
        for (double x : {1., 2., 1.5}) { in->set(x); node->eval(ctx); twin->eval(ctx); }
        auto changed = state;
        changed.at(key) = replacement;
        expectRefusedAlone(node, changed, true);
        writeState(path, "mm", changed);
        try {
            JsonFileStateStore(path).restore({node});
            FAIL() << "accepted invalid deque";
        } catch (const std::runtime_error& e) {
            const std::string message(e.what());
            EXPECT_TRUE(message.starts_with("RollingMinMaxNode 'mm': ")) << message;
            EXPECT_TRUE(message.contains("'" + key + "'")) << message;
        }
        const auto states = statesOf(path, {node, twin});
        ASSERT_EQ(states.at("mm"), states.at("twin"));
        for (int k = 1; k <= 10; ++k) {
            in->set(sample<double>(k));
            ASSERT_EQ(get_value<Range>(node->eval(ctx)), get_value<Range>(twin->eval(ctx)));
        }
    }
    writeState(path, "mm", state);
    auto fresh = RollingMinMaxNode::make("mm", in, 4);
    ASSERT_TRUE(JsonFileStateStore(path).restore({fresh}));
    EXPECT_EQ(statesOf(path, {fresh}).at("mm"), state);
}

TEST(JsonStoreTests, RollingMinMaxGoesOnFromAnyTickAsFromItsWindow) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    constexpr std::size_t window = 4096;
    auto in = firingInput<double>("x");
    auto restoreAt = [&](const std::string& name, std::uint64_t tick) {
        auto node = RollingMinMaxNode::make(name, in, window);
        writeState(path, name, {{"tick", tick},
            {"minDeq.values", {1., 2.}}, {"minDeq.ticks", {tick - window, tick - window / 2}},
            {"maxDeq.values", {9.}}, {"maxDeq.ticks", {tick - window / 2}}});
        EXPECT_TRUE(JsonFileStateStore(path).restore({node}));
        return node;
    };
    auto high = restoreAt("high", std::numeric_limits<std::uint64_t>::max() - (window - 1));
    auto low = restoreAt("low", window);
    const auto states = statesOf(path, {high, low});
    ASSERT_EQ(states.at("high"), states.at("low"));
    EvalContext ctx;
    using Range = std::pair<double, double>;
    for (std::size_t k = 0; k < 3 * window; ++k) {
        in->set(3.0 + static_cast<double>(k % 5));
        ASSERT_EQ(get_value<Range>(high->eval(ctx)), get_value<Range>(low->eval(ctx))) << k;
    }
}

TEST(JsonStoreTests, RollingStatsRefusesACountOtherThanItsSamples) {
    TempDir tmp;
    const auto path = tmp.file("snap.json");
    for (const auto& row : everyStatefulNode()) {
        Key count;
        if (row.name == "RollingStats") count = Key("/count");
        else if (row.name == "ZScoreNode") count = Key("/stats/count");
        else if (row.name == "OutlierGateNode") count = Key("/zscore/stats/count");
        else continue;
        auto state = savedAfter(path, row, 20);
        ASSERT_EQ(state.at(count), 3);
        for (int wrong : {2, 4, 1000}) {
            state.at(count) = wrong;
            // This error comes from the stats node, not from its enclosing bags.
            expectRefused(path, row, state, Key("/count"));
        }
    }
}

TEST(JsonStoreTests, AZScoreNodeGivesTheStatsItSharesTheirRestoredValue) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("snapshot.json"));
    auto old = firingInput<double>("old");
    auto saved = ZScoreNode::make("z", old, 8);
    EvalContext ctx;
    for (double n : {1., 2., 3.}) { old->set(n); saved->eval(ctx); }
    store.save({saved});
    auto input = firingInput<double>("x");
    auto stats = RollingStats::make("shared", input, 8);
    auto restored = ZScoreNode::make("z", input, stats);
    ASSERT_TRUE(store.restore({restored}));
    EXPECT_EQ(get_value<double>(stats->eval(ctx)), 2.);
    EXPECT_EQ(stats->filled(), 3U);
}

TEST(JsonStoreTests, ARestoreLeavesANodeTheSnapshotDoesNotHoldAsItWas) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("snapshot.json"));
    auto [x, saved] = makeWarmEwma("avg", 0.5, {1., 2., 3.});
    store.save({saved});
    auto restored = EWMANode::make("avg", x, 0.5);
    auto high = ThresholdNode<double>::make("high", x, 2., ThresholdNode<double>::Direction::Above);
    // A previous unfinished restore is not part of this snapshot.
    Json obj{{"triggered", false}, {"sampled", true}};
    dag::detail::JsonNodeState state(obj, "high", true);
    high->restoreState(state);
    ASSERT_TRUE(store.restore({restored, high}));
    EXPECT_TRUE(high->dirty());
    EvalContext ctx;
    EXPECT_TRUE(get_value<bool>(high->eval(ctx)));
}

// ─────────────────────────────────────────────────────────────────────────────
// JsonFileStateStore — what it logs
// ─────────────────────────────────────────────────────────────────────────────

using Level = LogCapture::Level;

std::vector<StatefulNodePtr> warmEwmas(const std::vector<std::string>& names) {
    std::vector<StatefulNodePtr> nodes;
    nodes.reserve(names.size());
    for (const auto& name : names) nodes.push_back(makeWarmEwma(name, 0.5, {1., 2., 3.}).second);
    return nodes;
}

std::shared_ptr<EWMANode> coldEwma(const std::string& name) {
    return EWMANode::make(name, Input<double>::make(name + "_inp", 0.), 0.5);
}

TEST(JsonStoreLogTests, ASaveLogsOneDebugLineAndNothingAbove) {
    TempDir tmp;
    const auto file = tmp.file("snapshot.json");
    JsonFileStateStore store(file);
    const auto nodes = warmEwmas({"a", "b", "c"});
    const LogCapture log;
    store.save(nodes);

    EXPECT_EQ(log.records().size(), 1U) << log.text();
    EXPECT_EQ(log.countFrom(Level::info), 0U) << log.text();
    EXPECT_EQ(log.count(Level::debug,
                        "JsonFileStateStore: saved 3 nodes to '" + file.string() + "'"), 1U)
        << log.text();
}

TEST(JsonStoreLogTests, AFullRestoreLogsOneInfoLine) {
    TempDir tmp;
    const auto file = tmp.file("snapshot.json");
    JsonFileStateStore store(file);
    store.save(warmEwmas({"a", "b", "c"}));
    const auto a = coldEwma("a");
    const auto b = coldEwma("b");
    const auto c = coldEwma("c");
    const LogCapture log;
    ASSERT_TRUE(store.restore({a, b, c}));

    EXPECT_EQ(log.records().size(), 1U) << log.text();
    EXPECT_EQ(log.count(Level::info,
                        "JsonFileStateStore: restored 3/3 nodes from '" + file.string() + "'"), 1U)
        << log.text();
    EXPECT_TRUE(c->isInitialized());
}

TEST(JsonStoreLogTests, ARestoreWithNodesMissingWarnsOnceAndNamesEachAtDebug) {
    TempDir tmp;
    const auto file = tmp.file("snapshot.json");
    JsonFileStateStore store(file);
    store.save(warmEwmas({"c"}));
    const auto a = coldEwma("a");
    const auto b = coldEwma("b");
    const auto c = coldEwma("c");
    const LogCapture log;
    ASSERT_TRUE(store.restore({a, b, c}));

    EXPECT_EQ(log.records().size(), 4U) << log.text();
    EXPECT_EQ(log.countFrom(Level::warn), 1U) << log.text();
    EXPECT_EQ(log.count(Level::warn, "JsonFileStateStore: 2 of 3 nodes have no saved state in '"
                                         + file.string() + "' — starting cold"), 1U)
        << log.text();
    EXPECT_EQ(log.count(Level::debug), 2U) << log.text();
    EXPECT_EQ(log.count(Level::debug, "JsonFileStateStore: no saved state for node 'a'"), 1U) << log.text();
    EXPECT_EQ(log.count(Level::debug, "JsonFileStateStore: no saved state for node 'b'"), 1U) << log.text();
    EXPECT_EQ(log.count(Level::info), 1U) << log.text();
    EXPECT_EQ(log.count(Level::info,
                        "JsonFileStateStore: restored 1/3 nodes from '" + file.string() + "'"), 1U)
        << log.text();
    EXPECT_FALSE(a->isInitialized());
    EXPECT_FALSE(b->isInitialized());
    EXPECT_TRUE(c->isInitialized());
}

TEST(JsonStoreLogTests, ARestoreThatANodeRefusesLogsNoMissingNode) {
    TempDir tmp;
    JsonFileStateStore store(tmp.file("snapshot.json"));
    const auto refusing = Writer::make("w", [](INodeState& s) { s["v"] = 1.; });
    store.save({refusing});
    // Refuses the snapshot's bag, then takes back its own when the store puts it back.
    refusing->read = [calls = 0](const INodeState&) mutable {
        if (++calls == 1) throw std::runtime_error("refused");
    };
    const auto missing = coldEwma("missing");
    const LogCapture log;
    try {
        store.restore({missing, refusing});
        FAIL() << "the restore did not throw";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "refused");
    }
    EXPECT_TRUE(log.records().empty()) << log.text();
    EXPECT_FALSE(missing->isInitialized());
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
