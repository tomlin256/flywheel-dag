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
// Five rows, each a whole run of its own:
//
//   no-link    a small chain over one AsyncInput, in an engine with no link.
//   idle-link  the same chain in an engine that also has an attached link,
//              which carries nothing during the measured cycles. The
//              difference from no-link is what a quiet link costs a cycle: one
//              flush that finds nothing and one frame node that is not dirty.
//   loopback   two engines in this process on a held in-process transport, one
//              double each way per cycle: a frame encoded, queued, delivered,
//              decoded and published in each direction.
//   socket     loopback's two engines and its drive, joined by a local socket
//              in place of the in-process transport: a listener and a connector
//              in this process, each stepped by hand. The difference from
//              loopback is what the socket costs with no scheduler in the
//              figure: a sendmsg() and the recv()s that find it, each way.
//   two-process  the far engine in a process of its own, which this program
//              starts (itself, with --peer). Both engines are in run() and both
//              transports have their threads. A cycle here is one round trip:
//              near sends x and waits for the y that answers it, so the time is
//              mostly four wake-ups through the scheduler. Its callbacks are
//              the near engine's alone.
//
// The columns are bench_hot_path's. no-link and idle-link compute the same
// chain, so their callbacks and checksums are equal by construction, and so are
// loopback's and socket's. The rows use only +, -, * and /, and CMake builds
// this file with -ffp-contract=off, so the checksum is the same on every
// platform. The two socket rows exist where the transport does
// (FLYWHEEL_DAG_HAS_LOCAL_SOCKET).
//
// Usage: bench_remote [cycles] [--invariants]

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "allocation_counter.hpp"
#include "bench_report.hpp"

#include <flywheel/dag.hpp>
#include <flywheel/dag_async.hpp>
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_remote.hpp>
#include <flywheel/dag_remote_local_socket.hpp>
#include <flywheel/dag_remote_transport.hpp>
#include <flywheel/dag_timeseries.hpp>

#include <spdlog/spdlog.h>

#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;   // POSIX leaves its declaration to the program
#endif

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

/// Steps both engines, with `deliver()` between, until each end of "ab" is attached.
template <typename Deliver>
void attach(Deliver&& deliver, async::Engine& a, async::Engine& b, const remote::Link& ab, const remote::Link& ba) {
    for (int i = 0; i < 8; ++i) {
        deliver();
        a.step();
        deliver();
        b.step();
    }
    deliver();
    if (!ab.status().attached() || !ba.status().attached())
        throw std::runtime_error("the two ends of the link did not attach");
}

void attach(remote::InProcessTransport& transport, async::Engine& a, async::Engine& b, const remote::Link& ab,
            const remote::Link& ba) {
    attach([&transport] { transport.pump(); }, a, b, ab, ba);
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

/// The near engine of loopback and of the socket rows: it sends x and reads y.
struct Near {
    template <typename OnY>
    Near(const remote::TransportPtr& transport, OnY&& onY)
        : signal(async::AsyncInput<double>::make("signal", 0.0)), endpoint(remote::Endpoint::make("near", transport)) {
        engine.addSource(signal);
        link = endpoint->link("ab");
        link->output<double>("x", signal);
        engine.addOutput<double>(link->input<double>("y", 0.0), std::forward<OnY>(onY));
        engine.install(endpoint);
    }

    async::Engine engine;
    Signal signal;
    remote::EndpointPtr endpoint;
    remote::LinkPtr link;
};

/// The far engine: it answers y = x / 2 + 1.
struct Far {
    template <typename OnAnswer>
    Far(const remote::TransportPtr& transport, OnAnswer&& onAnswer)
        : endpoint(remote::Endpoint::make("far", transport)) {
        link = endpoint->link("ab");
        const auto answer = ComputeNode<double, double>::make(
            "answer", {link->input<double>("x", 0.0)}, [](const double x) { return x / 2.0 + 1.0; });
        link->output<double>("y", answer);
        engine.addOutput<double>(answer, std::forward<OnAnswer>(onAnswer));
        engine.install(endpoint);
    }

    async::Engine engine;
    remote::EndpointPtr endpoint;
    remote::LinkPtr link;
};

bench::Row loopback(const long cycles) {
    const auto transport = remote::InProcessTransport::make();
    double sink  = 0.0;
    long   fired = 0;
    const auto count = [&sink, &fired](const double v) {
        sink += v;
        ++fired;
    };

    // near reads y a cycle after it sent the x that y answers.
    Near near(transport, count);
    Far far(transport, count);
    attach(*transport, near.engine, far.engine, *near.link, *far.link);

    return measure("loopback", cycles, sink, fired, [&](const long i) {
        near.signal->post(noise(i));
        near.engine.step();
        transport->pump();
        far.engine.step();
        transport->pump();
    });
}

#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET

/// A folder for a row's socket, removed with the row. Under /tmp: a socket's
/// path is at most 103 bytes on macOS, whose own temporary folder is long.
class SocketFolder {
public:
    SocketFolder() {
        std::string pattern = "/tmp/fwdl-bench-XXXXXX";
        if (::mkdtemp(pattern.data()) == nullptr) throw std::runtime_error("cannot make a folder for the socket");
        dir_ = pattern;
    }
    ~SocketFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(dir_, ignored);
    }
    SocketFolder(const SocketFolder&) = delete;
    SocketFolder& operator=(const SocketFolder&) = delete;
    SocketFolder(SocketFolder&&) = delete;
    SocketFolder& operator=(SocketFolder&&) = delete;

    std::string path() const { return (dir_ / "s").string(); }

private:
    std::filesystem::path dir_;   // a path, so that removing it builds nothing that could throw
};

bench::Row socket(const long cycles) {
    using namespace std::chrono_literals;
    const SocketFolder folder;
    remote::LocalSocketOptions options;
    options.retryInterval = 1ms;   // never due: the listener is there first
    options.stallTimeout = remote::LocalSocketOptions::never;
    options.drive = remote::LocalSocketOptions::Drive::Caller;
    const auto listening = remote::LocalSocketTransport::listen(folder.path(), options);
    const auto connecting = remote::LocalSocketTransport::connect(folder.path(), options);
    double sink  = 0.0;
    long   fired = 0;
    const auto count = [&sink, &fired](const double v) {
        sink += v;
        ++fired;
    };

    Near near(listening, count);
    Far far(connecting, count);
    attach([&] {
        connecting->step();
        listening->step();
    }, near.engine, far.engine, *near.link, *far.link);

    // loopback's drive: where it pumps what near sent, far's transport reads
    // it, and where it pumps what far sent, near's does.
    return measure("socket", cycles, sink, fired, [&](const long i) {
        near.signal->post(noise(i));
        near.engine.step();
        connecting->step();
        far.engine.step();
        listening->step();
    });
}

/// Short only so that a process that starts before its peer is not slow to find it.
remote::LocalSocketOptions threadedOptions() {
    using namespace std::chrono_literals;
    remote::LocalSocketOptions options;
    options.retryInterval = 1ms;
    options.stallTimeout = remote::LocalSocketOptions::never;
    return options;
}

/// What this program does as `--peer <path>`: the far engine of two-process,
/// until the near one goes.
int peer(const std::string& path) {
    spdlog::set_level(spdlog::level::off);   // stdout is the near process's report
    const auto transport = remote::LocalSocketTransport::connect(path, threadedOptions());
    Far far(transport, [](const double) {});
    bool attached = false;
    far.engine.addOutput<remote::LinkStatus>(far.link->statusNode(), [&](const remote::LinkStatus& status) {
        if (status.attached()) attached = true;
        if (attached && status.state == remote::LinkState::Absent) far.engine.stop();
    });
    far.engine.run();
    return 0;
}

/// This program, started again as the far process. One that has not been waited
/// for is killed with its owner, so a row that fails leaves nothing running.
class FarProcess {
public:
    FarProcess(const std::string& self, const std::string& path) {
        std::string program = self;
        std::string flag = "--peer";
        std::string where = path;
        char* const arguments[] = {program.data(), flag.data(), where.data(), nullptr};
        if (::posix_spawn(&pid_, program.c_str(), nullptr, nullptr, arguments, environ) != 0)
            throw std::runtime_error("cannot start '" + self + "' as the far process");
    }
    ~FarProcess() {
        if (pid_ <= 0) return;
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, nullptr, 0);
    }
    FarProcess(const FarProcess&) = delete;
    FarProcess& operator=(const FarProcess&) = delete;
    FarProcess(FarProcess&&) = delete;
    FarProcess& operator=(FarProcess&&) = delete;

    /// Waits for it to end. True if it ended itself, with status 0.
    bool endedWell() {
        int status = 0;
        const bool waited = ::waitpid(pid_, &status, 0) == pid_;
        pid_ = -1;
        return waited && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

private:
    pid_t pid_ = -1;
};

bench::Row twoProcess(const long cycles, const std::string& self) {
    const SocketFolder folder;
    const std::string path = folder.path();
    double sink  = 0.0;
    long   fired = 0;
    std::optional<FarProcess> far;
    bench::Row row{};
    {
        const auto transport = remote::LocalSocketTransport::listen(path, threadedOptions());
        // A run() ends on what it waits for: the attach first, and then, in
        // each round trip, the y that answers the x just sent.
        async::Engine* engine = nullptr;
        bool tripping = false;
        Near near(transport, [&sink, &fired, &engine, &tripping](const double v) {
            sink += v;
            ++fired;
            if (tripping) engine->stop();
        });
        engine = &near.engine;
        near.engine.addOutput<remote::LinkStatus>(near.link->statusNode(), [&](const remote::LinkStatus& status) {
            if (!tripping && status.attached()) engine->stop();
        });

        far.emplace(self, path);
        near.engine.run();
        if (!near.link->status().attached()) throw std::runtime_error("the far process did not attach");
        tripping = true;

        // One round trip: x goes, and the run() ends on the y that answers it.
        // No two x in a row are equal, so every y is a change and is delivered.
        row = measure("two-process", cycles, sink, fired, [&](const long i) {
            near.signal->post(noise(i));
            near.engine.run();
        });
    }
    // The near end has gone, which is what ends the far process.
    if (!far->endedWell()) throw std::runtime_error("the far process did not end as it should");
    return row;
}

#endif  // FLYWHEEL_DAG_HAS_LOCAL_SOCKET

}  // namespace

int main(int argc, char** argv) try {
#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET
    if (argc == 3 && std::string_view(argv[1]) == "--peer") return peer(argv[2]);
#endif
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
#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET
        socket(options.cycles),
        twoProcess(options.cycles, argv[0]),
#endif
    };
    const std::string out = options.invariants ? bench::invariants(options.cycles, rows)
                                               : bench::table(options.cycles, rows);
    std::fputs(out.c_str(), stdout);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s: %s\n", argv[0], e.what());
    return 1;
}
