// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// bench_remote.cpp — what a link to another engine costs a cycle.
//
// A measurement tool, not a test, built and run like bench_hot_path:
//
//     cmake --build --preset relwithdebinfo-macos-arm64 --target bench_remote
//     B=build/relwithdebinfo-macos-arm64/bin/bench_remote
//     $B                # 200000 measured cycles per row
//     $B --invariants   # the exact columns only
//
// Three rows, each a whole run of its own:
//
//   no-link    a small chain over one AsyncInput, in an engine with no link.
//   idle-link  the same chain in an engine that also has an attached link,
//              which carries nothing during the measured cycles. The
//              difference from no-link is what a quiet link costs a cycle: one
//              flush that finds nothing and one frame node that is not dirty.
//   loopback   two engines in this process on a held in-process transport, one
//              double each way per cycle: a frame encoded, queued, delivered,
//              decoded and published in each direction.
//
// The columns are bench_hot_path's. no-link and idle-link compute the same
// chain, so their callbacks and checksums are equal by construction. The rows
// use only +, -, * and /, and CMake builds this file with -ffp-contract=off, so
// the checksum is the same on every platform.
//
// Usage: bench_remote [cycles] [--invariants]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "allocation_counter.hpp"
#include "bench_report.hpp"

#include <flywheel/dag.hpp>
#include <flywheel/dag_async.hpp>
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_remote.hpp>
#include <flywheel/dag_remote_transport.hpp>
#include <flywheel/dag_timeseries.hpp>

using namespace dag;

namespace {

/// Cycles each row runs before measuring, so that every buffer a link or a
/// node keeps has reached its size.
constexpr long kWarmupCycles = 1000;

// splitmix64, as in bench_hot_path: a fully specified generator, so every
// platform sees the same signal.
std::uint64_t splitmix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/// Uniform in [-1, 1): the top 53 bits of the hash, scaled.
double noise(const long i) {
    return static_cast<double>(splitmix64(static_cast<std::uint64_t>(i)) >> 11) * 0x1.0p-52 - 1.0;
}

/// Runs the warm-up, then `cycles` more with the allocation counter on.
/// `drive(i)` runs cycle i. `sink` and `fired` are what the row's output
/// callbacks write to, and only the measured cycles count.
template <typename Drive>
bench::Row measure(const char* name, const long cycles, double& sink, long& fired, Drive&& drive) {
    for (long i = 0; i < kWarmupCycles; ++i) drive(i);

    sink  = 0.0;
    fired = 0;
    allocation_counter::start();
    const auto t0 = std::chrono::steady_clock::now();
    for (long i = kWarmupCycles; i < kWarmupCycles + cycles; ++i) drive(i);
    const auto t1 = std::chrono::steady_clock::now();
    const long allocs = allocation_counter::stop();

    const double n  = static_cast<double>(cycles);
    const double ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return { name, ns / n, static_cast<double>(allocs) / n, fired, sink };
}

using Signal = std::shared_ptr<async::AsyncInput<double>>;

/// signal ── EWMANode ── × 2 ── + signal → out. Returns the signal.
Signal addChain(async::Engine& engine, double& sink, long& fired) {
    const Signal signal = async::AsyncInput<double>::make("signal", 0.0);
    engine.addSource(signal);
    const auto smooth = ts::EWMANode::make("smooth", signal, 0.1);
    const auto doubled = ComputeNode<double, double>::make("doubled", {smooth}, [](const double v) { return v * 2.0; });
    const auto total = ComputeNode<double, double, double>::make(
        "total", {doubled, signal}, [](const double a, const double b) { return a + b; });
    engine.addOutput<double>(total, [&sink, &fired](const double v) {
        sink += v;
        ++fired;
    });
    return signal;
}

bench::Row noLink(const long cycles) {
    async::Engine engine;
    double sink  = 0.0;
    long   fired = 0;
    const Signal signal = addChain(engine, sink, fired);
    return measure("no-link", cycles, sink, fired, [&](const long i) {
        signal->post(noise(i));
        engine.step();
    });
}

/// Steps both engines, delivering between, until each end of "ab" is attached.
void attach(remote::InProcessTransport& transport, async::Engine& a, async::Engine& b, const remote::Link& ab,
            const remote::Link& ba) {
    for (int i = 0; i < 8; ++i) {
        transport.pump();
        a.step();
        transport.pump();
        b.step();
    }
    transport.pump();
    if (!ab.status().attached() || !ba.status().attached())
        throw std::runtime_error("the two ends of the link did not attach");
}

bench::Row idleLink(const long cycles) {
    const auto transport = remote::InProcessTransport::make();
    async::Engine engine;
    async::Engine peer;
    double sink  = 0.0;
    long   fired = 0;
    const Signal signal = addChain(engine, sink, fired);

    // One edge each way, each a value that never moves again, and each read by
    // an output so that the engine evaluates it.
    const auto endpoint = remote::Endpoint::make("near", transport);
    const auto link = endpoint->link("ab");
    link->output<double>("held", engine.makeInput<double>("held", 1.0));
    engine.addOutput<double>(link->input<double>("level", 0.0), [&sink, &fired](const double v) {
        sink += v;
        ++fired;
    });
    engine.install(endpoint);

    const auto peerEndpoint = remote::Endpoint::make("far", transport);
    const auto peerLink = peerEndpoint->link("ab");
    peerLink->output<double>("level", peer.makeInput<double>("level", 2.0));
    peer.addOutput<double>(peerLink->input<double>("held", 0.0), [](const double) {});
    peer.install(peerEndpoint);
    attach(*transport, engine, peer, *link, *peerLink);

    return measure("idle-link", cycles, sink, fired, [&](const long i) {
        signal->post(noise(i));
        engine.step();
    });
}

bench::Row loopback(const long cycles) {
    const auto transport = remote::InProcessTransport::make();
    async::Engine near;
    async::Engine far;
    double sink  = 0.0;
    long   fired = 0;
    const auto count = [&sink, &fired](const double v) {
        sink += v;
        ++fired;
    };

    // near sends x; far answers y = x / 2 + 1; near reads y a cycle later.
    const Signal signal = async::AsyncInput<double>::make("signal", 0.0);
    near.addSource(signal);
    const auto nearEndpoint = remote::Endpoint::make("near", transport);
    const auto nearLink = nearEndpoint->link("ab");
    nearLink->output<double>("x", signal);
    near.addOutput<double>(nearLink->input<double>("y", 0.0), count);
    near.install(nearEndpoint);

    const auto farEndpoint = remote::Endpoint::make("far", transport);
    const auto farLink = farEndpoint->link("ab");
    const auto answer = ComputeNode<double, double>::make(
        "answer", {farLink->input<double>("x", 0.0)}, [](const double x) { return x / 2.0 + 1.0; });
    farLink->output<double>("y", answer);
    far.addOutput<double>(answer, count);
    far.install(farEndpoint);
    attach(*transport, near, far, *nearLink, *farLink);

    return measure("loopback", cycles, sink, fired, [&](const long i) {
        signal->post(noise(i));
        near.step();
        transport->pump();
        far.step();
        transport->pump();
    });
}

}  // namespace

int main(int argc, char** argv) try {
    const bench::Options options = bench::parseArgs(argc, argv);
    if (!options.error.empty() || options.queueArrivals) {
        std::fprintf(stderr, "%s: %s\nusage: %s [cycles] [--invariants]\n", argv[0],
                     options.error.empty() ? "--queue-arrivals is bench_hot_path's" : options.error.c_str(), argv[0]);
        return 2;
    }

    // Every row runs before anything prints, so a failure never leaves a
    // partial result that reads as a complete one.
    const std::vector<bench::Row> rows = {
        noLink(options.cycles),
        idleLink(options.cycles),
        loopback(options.cycles),
    };
    const std::string out = options.invariants ? bench::invariants(options.cycles, rows)
                                               : bench::table(options.cycles, rows);
    std::fputs(out.c_str(), stdout);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s: %s\n", argv[0], e.what());
    return 1;
}
