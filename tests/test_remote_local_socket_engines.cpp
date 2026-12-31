// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_local_socket_engines.cpp — engines joined by a LocalSocketTransport.
//
// The first tests keep both engines in this process and step them and their
// transports from one thread, as test_remote_engines.cpp steps an
// InProcessTransport. The last runs the far engine in a process of its own:
// this program started again with --peer. Nothing there reads a clock either.
// Each wait is an Engine::run() that an output callback stops, so the test ends
// when the thing has happened; ctest's TIMEOUT bounds a hang and decides nothing.

#include <gtest/gtest.h>

#include "flywheel/dag_remote_local_socket.hpp"

#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "flywheel/dag.hpp"
#include "flywheel/dag_async.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_remote.hpp"
#include "log_capture.hpp"

extern char** environ;   // POSIX leaves its declaration to the program

namespace {

using namespace std::chrono_literals;

using dag::ComputeNode;
using dag::async::Engine;
using dag::remote::Bytes;
using dag::remote::ByteSpan;
using dag::remote::ChannelPtr;
using dag::remote::Endpoint;
using dag::remote::EndpointPtr;
using dag::remote::IChannel;
using dag::remote::LinkPtr;
using dag::remote::LinkState;
using dag::remote::LinkStatus;
using dag::remote::LocalSocketOptions;
using dag::remote::LocalSocketTransport;
using dag::remote::Overflow;
namespace protocol = dag::remote::protocol;

using TransportPtr = std::shared_ptr<LocalSocketTransport>;

constexpr auto kRetry = 100ms;

/// This program's own path, for the test that starts it again.
std::string self;   // main() sets it once

constexpr int kLast = 500;        // the last number the two processes pass
constexpr int kStop = 1000000;    // tells the far process to end

LocalSocketOptions stepped() {
    LocalSocketOptions o;
    o.retryInterval = kRetry;
    o.stallTimeout = 1s;
    o.drive = LocalSocketOptions::Drive::Caller;
    return o;
}

/// Short only so that a process that starts before its peer is not slow to find
/// it. Nothing asserts on it.
LocalSocketOptions threaded() {
    LocalSocketOptions o;
    o.retryInterval = 1ms;
    o.stallTimeout = LocalSocketOptions::never;
    return o;
}

class LocalSocketEngines : public ::testing::Test {
protected:
    void SetUp() override {
        // Under /tmp: a socket's path is at most 103 bytes on macOS.
        std::string pattern = "/tmp/fwdl-XXXXXX";
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
        dir_ = pattern;
        path_ = dir_ + "/s";
    }

    void TearDown() override { std::filesystem::remove_all(dir_); }

    std::string dir_;
    std::string path_;
};

/// The listening side: it sends `level` and reads `echo`, and keeps every event
/// the far side publishes in a queue of `bound`.
struct Near {
    explicit Near(const std::string& path, const std::size_t bound = 64, const Overflow overflow = Overflow::DropOldest)
        : transport(LocalSocketTransport::listen(path, stepped())), endpoint(Endpoint::make("near", transport)) {
        link = endpoint->link("ab");
        level = engine.makeInput<double>("level", 1.0);
        link->output<double>("level", level);
        echo = link->input<double>("echo", -1.0);
        events = link->queue<double>("event", bound, overflow);
        engine.addOutput<std::vector<double>>(events, [this](const std::vector<double>& batch) {
            seen.insert(seen.end(), batch.begin(), batch.end());
        });
        engine.install(endpoint);
    }

    TransportPtr transport;
    Engine engine;
    EndpointPtr endpoint;
    LinkPtr link;
    dag::InputPtr<double> level;
    dag::remote::RemoteInputPtr<double> echo;
    dag::remote::RemoteQueuePtr<double> events;
    std::vector<double> seen;
};

/// The connecting side: it answers `level` with twice it, and publishes `base`
/// as an event.
struct Far {
    explicit Far(const std::string& path)
        : transport(LocalSocketTransport::connect(path, stepped())), endpoint(Endpoint::make("far", transport)) {
        link = endpoint->link("ab");
        heard = link->input<double>("level", -1.0);
        twice = ComputeNode<double, double>::make("twice", {heard}, [](const double v) { return 2.0 * v; });
        link->output<double>("echo", twice);
        base = engine.makeInput<double>("base", 0.0);
        link->output<double>("event", base);
        engine.install(endpoint);
    }

    TransportPtr transport;
    Engine engine;
    EndpointPtr endpoint;
    LinkPtr link;
    dag::remote::RemoteInputPtr<double> heard;
    dag::NodePtr twice;
    dag::InputPtr<double> base;
};

/// One cycle of each, with everything either sent carried across. `elapsed` is
/// handed to the connector, which is the side that retries.
void round(Near& near, Far& far, const LocalSocketOptions::Duration elapsed = 0ns) {
    near.engine.step();
    near.transport->step();
    far.transport->step(elapsed);
    far.engine.step();
    far.transport->step();
    near.transport->step();
}

TEST_F(LocalSocketEngines, TwoEnginesAttachAndAValueCrossesEachWayOneCycleOfEach) {
    Near near(path_);
    Far far(path_);
    for (int i = 0; i < 4; ++i) round(near, far);
    EXPECT_EQ(near.link->status(), (LinkStatus{LinkState::Attached, 1}));
    EXPECT_EQ(far.link->status(), (LinkStatus{LinkState::Attached, 1}));
    EXPECT_EQ(far.heard->current(), 1.0);
    EXPECT_EQ(near.echo->current(), 2.0);

    // Set between cycles: the near engine's next cycle sends it.
    const std::uint64_t farCycle = far.engine.cycleCount();
    near.level->set(5.0);
    near.engine.step();
    far.transport->step();
    EXPECT_EQ(far.heard->current(), 1.0);   // across the boundary: not before the far engine cycles
    far.engine.step();
    EXPECT_EQ(far.engine.cycleCount(), farCycle + 1);
    EXPECT_EQ(far.heard->current(), 5.0);
    // The far engine's same cycle computed the answer and sent it.
    near.transport->step();
    EXPECT_EQ(near.echo->current(), 2.0);   // not before the near engine cycles
    near.engine.step();
    EXPECT_EQ(near.echo->current(), 10.0);
}

/// A far end that is no link: it says hello with whatever version the test
/// gives it, and keeps what the link answers.
class HandPeer : public dag::remote::IChannelHandler {
public:
    explicit HandPeer(const std::uint16_t version) : version_(version) {}

    void onUp(IChannel& channel) override {
        Bytes bytes;
        dag::remote::WireWriter out(bytes);
        protocol::writeHello(out, protocol::Hello{version_, "ab", {}, {}});
        channel.send(bytes);
    }
    void onMessage(IChannel&, const ByteSpan message) override {
        dag::remote::WireReader in(message, "the link's message");
        if (static_cast<protocol::Message>(in.u8()) == protocol::Message::Refuse) refusals.push_back(in.text());
    }
    void onWritable(IChannel&) override {}
    void onDown() override {}

    std::vector<std::string> refusals;

private:
    std::uint16_t version_;
};

TEST_F(LocalSocketEngines, APeerOfAnotherProtocolVersionIsJoinedByTheTransportAndRefusedByTheLink) {
    const LogCapture log;
    Near near(path_);
    const TransportPtr transport = LocalSocketTransport::connect(path_, stepped());
    const auto peer = std::make_shared<HandPeer>(static_cast<std::uint16_t>(dag::remote::kProtocolVersion + 1));
    const ChannelPtr channel = transport->open("ab", peer);
    for (int i = 0; i < 4; ++i) {
        near.engine.step();
        near.transport->step();
        transport->step();
    }
    EXPECT_EQ(near.link->status(), (LinkStatus{LinkState::Refused, 0}));
    EXPECT_EQ(near.link->refusal(), "the peer speaks protocol version 2 and this end speaks 1");
    ASSERT_EQ(peer->refusals.size(), 1U);
    EXPECT_EQ(peer->refusals[0], "the peer speaks protocol version 2 and this end speaks 1");
    EXPECT_EQ(near.echo->current(), -1.0);
}

TEST_F(LocalSocketEngines, AQueueDeclaredDetachThatOverflowsPartsTheLinkWhichAttachesAgain) {
    const LogCapture log;
    Near near(path_, 2, Overflow::Detach);
    Far far(path_);
    for (int i = 0; i < 4; ++i) round(near, far);
    ASSERT_EQ(near.link->status(), (LinkStatus{LinkState::Attached, 1}));
    near.seen.clear();

    // Four cycles of the far engine to none of the near one: the third value
    // finds the queue full, and the link closes its channel and opens it again
    // from inside the message.
    for (const double value : {11.0, 12.0, 13.0, 14.0}) {
        far.base->set(value);
        far.engine.step();
    }
    near.transport->step();
    near.engine.step();
    EXPECT_EQ(near.link->status(), (LinkStatus{LinkState::Absent, 1}));
    EXPECT_EQ(log.count(LogCapture::Level::warn, "queue 'event' is full at 2 and is declared Overflow::Detach"), 1U)
        << log.text();

    // The connector finds its connection closed, and tries again at its interval.
    round(near, far);
    EXPECT_EQ(far.link->status(), (LinkStatus{LinkState::Absent, 1}));
    round(near, far, kRetry);
    for (int i = 0; i < 4; ++i) round(near, far);
    EXPECT_EQ(near.link->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_EQ(far.link->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_EQ(near.echo->current(), 2.0);
    // A queue starts empty at an attach: the far side's next value is the next it reads.
    near.seen.clear();
    far.base->set(15.0);
    for (int i = 0; i < 2; ++i) round(near, far);
    EXPECT_EQ(near.seen, std::vector<double>{15.0});
}

TEST_F(LocalSocketEngines, AListeningEngineThatGoesAndComesBackIsAbsentAndThenAttachedAgain) {
    Far far(path_);
    auto near = std::make_unique<Near>(path_);
    for (int i = 0; i < 4; ++i) round(*near, far);
    ASSERT_EQ(far.link->status(), (LinkStatus{LinkState::Attached, 1}));
    EXPECT_EQ(far.heard->current(), 1.0);

    near.reset();
    far.transport->step();
    far.engine.step();
    EXPECT_EQ(far.link->status(), (LinkStatus{LinkState::Absent, 1}));
    EXPECT_EQ(far.heard->current(), -1.0);   // the absent value, in the same cycle

    near = std::make_unique<Near>(path_);
    near->level->set(7.0);
    round(*near, far, kRetry);
    for (int i = 0; i < 4; ++i) round(*near, far);
    EXPECT_EQ(far.link->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_EQ(far.heard->current(), 7.0);
    EXPECT_EQ(near->echo->current(), 14.0);
}

// ── Two processes ────────────────────────────────────────────────────────────

/// What this program does as `--peer <path>`: an engine that answers each ping
/// with the same number, until it hears kStop or its peer goes.
int runPeer(const std::string& path) {
    const TransportPtr transport = LocalSocketTransport::connect(path, threaded());
    Engine far;
    const auto endpoint = Endpoint::make("far", transport);
    const auto link = endpoint->link("ab");
    const auto heard = link->input<int>("ping", -1);
    const auto answer = ComputeNode<int, int>::make("answer", {heard}, [](const int value) { return value; });
    link->output<int>("pong", answer);
    bool attached = false;
    int result = 0;
    far.addOutput<int>(answer, [&](const int value) {
        if (value == kStop) far.stop();   // after this cycle
    });
    far.addOutput<LinkStatus>(link->statusNode(), [&](const LinkStatus& status) {
        if (status.attached()) attached = true;
        if (attached && status.state == LinkState::Absent) {
            result = 3;   // the test went without saying stop: do not outlive it
            far.stop();
        }
    });
    far.install(endpoint);
    far.run();
    return result;
}

/// This program, started again as the far process. One that has not been waited
/// for is killed with its owner, so a test that fails leaves nothing running.
class Peer {
public:
    explicit Peer(const std::string& path) {
        std::string program = self;
        std::string flag = "--peer";
        std::string where = path;
        char* const arguments[] = {program.data(), flag.data(), where.data(), nullptr};
        if (::posix_spawn(&pid_, program.c_str(), nullptr, nullptr, arguments, environ) != 0) pid_ = -1;
    }
    ~Peer() {
        if (pid_ <= 0) return;
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, nullptr, 0);
    }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;
    Peer(Peer&&) = delete;
    Peer& operator=(Peer&&) = delete;

    bool started() const { return pid_ > 0; }
    void kill() const { ::kill(pid_, SIGKILL); }

    /// Waits for it to end. Its exit status, or minus the signal that ended it.
    int ended() {
        int status = 0;
        const bool waited = ::waitpid(pid_, &status, 0) == pid_;
        pid_ = -1;
        if (!waited) return -1000;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    }

private:
    pid_t pid_ = -1;
};

TEST_F(LocalSocketEngines, TwoProcessesPassAValueBackAndForthAndOneThatIsKilledIsAbsentUntilItIsStartedAgain) {
    ASSERT_FALSE(self.empty());
    const TransportPtr transport = LocalSocketTransport::listen(path_, threaded());
    Engine near;
    const auto endpoint = Endpoint::make("near", transport);
    const auto link = endpoint->link("ab");
    const auto ping = dag::async::AsyncInput<int>::make("ping", 0);
    near.addSource(ping);
    link->output<int>("ping", ping);
    const auto pong = link->input<int>("pong", -1);

    enum class Until : std::uint8_t { TheLastAnswer, Absent };
    Until until = Until::TheLastAnswer;
    std::vector<int> answers;
    std::vector<LinkStatus> statuses;
    near.addOutput<int>(pong, [&](const int value) {
        if (value < 0) return;   // nobody there, or the far end before a ping reached it
        answers.push_back(value);
        if (value != kLast) {
            ping->post(value + 1);
        } else if (until == Until::TheLastAnswer) {
            near.stop();
        }
    });
    near.addOutput<LinkStatus>(link->statusNode(), [&](const LinkStatus& status) {
        statuses.push_back(status);
        if (until == Until::Absent && status.state == LinkState::Absent) near.stop();
    });
    near.install(endpoint);

    // Each ping is sent in answer to the one before, so none is skipped.
    std::optional<Peer> peer(std::in_place, path_);
    ASSERT_TRUE(peer->started());
    near.run();
    ASSERT_EQ(answers.size(), static_cast<std::size_t>(kLast) + 1);
    for (int i = 0; i <= kLast; ++i) ASSERT_EQ(answers[static_cast<std::size_t>(i)], i);
    EXPECT_EQ(link->status(), (LinkStatus{LinkState::Attached, 1}));

    // A process that is killed says nothing: the kernel closes its socket.
    until = Until::Absent;
    peer->kill();
    EXPECT_EQ(peer->ended(), -SIGKILL);
    near.run();
    EXPECT_EQ(link->status(), (LinkStatus{LinkState::Absent, 1}));
    EXPECT_EQ(pong->current(), -1);

    // Started again, it reads this engine's current ping at the attach and
    // answers it.
    until = Until::TheLastAnswer;
    answers.clear();
    peer.emplace(path_);
    ASSERT_TRUE(peer->started());
    near.run();
    EXPECT_EQ(answers, std::vector<int>{kLast});
    EXPECT_EQ(link->status(), (LinkStatus{LinkState::Attached, 2}));

    // Told to stop, it ends itself.
    ping->post(kStop);
    near.step();
    EXPECT_EQ(peer->ended(), 0);
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string_view(argv[1]) == "--peer") return runPeer(argv[2]);
    self = argv[0];
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
} catch (const std::exception& e) {
    std::fprintf(stderr, "test_remote_local_socket_engines: %s\n", e.what());
    return 2;
}

#else  // no sockets here

TEST(LocalSocketEngines, AreNotOnThisPlatform) { SUCCEED(); }

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

#endif
