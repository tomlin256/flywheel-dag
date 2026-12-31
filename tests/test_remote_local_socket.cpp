// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_local_socket.cpp — the transport contract, as LocalSocketTransport
// keeps it over a Unix domain socket.
//
// Every test is one thread and reads no clock. A transport does nothing until
// step(), and every effect of one end's step on a local socket is visible to the
// other end's next step, so a test steps the two in turn and waits for nothing.
// Time is what a test hands to step().

#include <gtest/gtest.h>

#include "flywheel/dag_remote_local_socket.hpp"

#ifdef FLYWHEEL_DAG_HAS_LOCAL_SOCKET

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <memory>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "allocation_counter.hpp"
#include "log_capture.hpp"

namespace {

using namespace std::chrono_literals;

using dag::remote::Bytes;
using dag::remote::ByteSpan;
using dag::remote::ChannelPtr;
using dag::remote::IChannel;
using dag::remote::LocalSocketOptions;
using dag::remote::LocalSocketTransport;

using TransportPtr = std::shared_ptr<LocalSocketTransport>;
using Told = std::vector<std::string>;

constexpr auto kRetry = 100ms;
constexpr auto kStall = 1s;

Bytes bytesOf(std::initializer_list<int> values) {
    Bytes out;
    for (const int v : values) out.push_back(static_cast<std::byte>(v));
    return out;
}

Bytes textOf(const std::string_view text) {
    Bytes out;
    for (const char c : text) out.push_back(static_cast<std::byte>(c));
    return out;
}

/// `count` bytes that depend on their place and on `seed`.
Bytes pattern(const std::size_t count, const unsigned seed) {
    Bytes out(count);
    for (std::size_t i = 0; i < count; ++i) out[i] = static_cast<std::byte>((i * 31U + seed) & 0xFFU);
    return out;
}

/// Writes down what it is told: "up", "down", "writable", or a message: its
/// bytes as decimal numbers ("1,2") when it has at most eight, and its length
/// ("[1000]") when it has more. `messages` holds every message whole.
class Recorder : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override { told.emplace_back("up"); }
    void onMessage(IChannel&, const ByteSpan message) override {
        messages.emplace_back(message.begin(), message.end());
        if (message.size() > 8) {
            told.push_back("[" + std::to_string(message.size()) + "]");
            return;
        }
        std::string text;
        for (const std::byte b : message) {
            if (!text.empty()) text += ',';
            text += std::to_string(static_cast<int>(b));
        }
        told.push_back(std::move(text));
    }
    void onWritable(IChannel&) override { told.emplace_back("writable"); }
    void onDown() override { told.emplace_back("down"); }

    /// What it was told since the last call.
    Told take() { return std::exchange(told, {}); }

    Told told;
    std::vector<Bytes> messages;
};

/// Counts, and allocates nothing.
class Counter : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override { ++ups; }
    void onMessage(IChannel&, const ByteSpan message) override {
        ++messages;
        bytes += message.size();
    }
    void onWritable(IChannel&) override {}
    void onDown() override { ++downs; }

    long ups = 0;
    long downs = 0;
    long messages = 0;
    std::size_t bytes = 0;
};

/// A socket the test reads and writes itself: a peer that is not this transport.
class RawSocket {
public:
    RawSocket() = default;
    explicit RawSocket(const int fd) : fd_(fd) {}
    ~RawSocket() { close(); }
    RawSocket(const RawSocket&) = delete;
    RawSocket& operator=(const RawSocket&) = delete;
    RawSocket(RawSocket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    RawSocket& operator=(RawSocket&&) = delete;

    static sockaddr_un address(const std::string& path) {
        sockaddr_un where{};
        where.sun_family = AF_UNIX;
        path.copy(where.sun_path, sizeof(where.sun_path) - 1);
        return where;
    }

    /// Connected to whatever listens at `path`; not open if nothing does.
    static RawSocket connectTo(const std::string& path) {
        RawSocket peer(::socket(AF_UNIX, SOCK_STREAM, 0));
        const sockaddr_un where = address(path);
        if (::connect(peer.fd_, reinterpret_cast<const sockaddr*>(&where), sizeof(where)) != 0) peer.close();
        peer.dontBlock();
        return peer;
    }

    /// Bound to `path` and listening.
    static RawSocket listenAt(const std::string& path) {
        RawSocket listener(::socket(AF_UNIX, SOCK_STREAM, 0));
        const sockaddr_un where = address(path);
        if (::bind(listener.fd_, reinterpret_cast<const sockaddr*>(&where), sizeof(where)) != 0
            || ::listen(listener.fd_, 8) != 0) {
            listener.close();
        }
        listener.dontBlock();
        return listener;
    }

    /// The next connection waiting on a listener; not open if there is none.
    RawSocket accept() const {
        RawSocket peer(::accept(fd_, nullptr, nullptr));
        peer.dontBlock();
        return peer;
    }

    bool open() const { return fd_ >= 0; }

    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    void write(const Bytes& bytes) const {
        const ssize_t taken = ::send(fd_, bytes.data(), bytes.size(), 0);
        ASSERT_EQ(taken, static_cast<ssize_t>(bytes.size()));
    }

    /// Everything that has arrived. `closed` says whether the peer has closed.
    Bytes read(bool* closed = nullptr) const {
        Bytes out;
        std::array<std::byte, 4096> chunk{};
        if (closed != nullptr) *closed = false;
        for (;;) {
            const ssize_t got = ::recv(fd_, chunk.data(), chunk.size(), 0);
            if (got > 0) {
                out.insert(out.end(), chunk.begin(), chunk.begin() + got);
                continue;
            }
            // 0 is a peer that closed; an error other than "nothing yet" is one
            // that was reset, which is the same to a test.
            if (closed != nullptr) *closed = got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK);
            return out;
        }
    }

    bool peerClosed() const {
        bool closed = false;
        read(&closed);
        return closed;
    }

private:
    /// Reads and writes return at once from here on.
    void dontBlock() const {
        if (!open()) return;
        const unsigned flags = static_cast<unsigned>(::fcntl(fd_, F_GETFL)) | static_cast<unsigned>(O_NONBLOCK);
        ::fcntl(fd_, F_SETFL, static_cast<int>(flags));
    }

    int fd_ = -1;
};

/// What a connector of this transport sends first, for link `name` at `version`.
Bytes askFor(const std::string_view name, const int version = 1) {
    Bytes out = textOf("FWDL");
    out.push_back(static_cast<std::byte>(version));
    out.push_back(std::byte{0});
    out.push_back(static_cast<std::byte>(name.size()));
    out.push_back(std::byte{0});
    const Bytes text = textOf(name);
    out.insert(out.end(), text.begin(), text.end());
    return out;
}

/// What a listener of this transport answers: 1 is joined.
Bytes answerOf(const int verdict, const int version = 1) {
    Bytes out = textOf("FWDL");
    out.push_back(static_cast<std::byte>(version));
    out.push_back(std::byte{0});
    out.push_back(static_cast<std::byte>(verdict));
    return out;
}

class LocalSocket : public ::testing::Test {
protected:
    void SetUp() override {
        // Under /tmp and not std::filesystem::temp_directory_path(): a socket's
        // path is at most 103 bytes on macOS, and its temporary folder is long.
        std::string pattern = "/tmp/fwdl-XXXXXX";
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
        dir_ = pattern;
        path_ = dir_ + "/s";
    }

    void TearDown() override { std::filesystem::remove_all(dir_); }

    static LocalSocketOptions options() {
        LocalSocketOptions o;
        o.retryInterval = kRetry;
        o.stallTimeout = kStall;
        o.drive = LocalSocketOptions::Drive::Caller;
        return o;
    }

    TransportPtr listener(const LocalSocketOptions& o = options()) const {
        return LocalSocketTransport::listen(path_, o);
    }
    TransportPtr connector(const LocalSocketOptions& o = options()) const {
        return LocalSocketTransport::connect(path_, o);
    }

    /// Step both until neither has anything left to tell. Enough for whatever
    /// fits a socket's buffer; a message that does not is stepped by until().
    static void settle(const TransportPtr& a, const TransportPtr& b) {
        for (int quiet = 0, rounds = 0; quiet < 2 && rounds < 100000; ++rounds)
            quiet = a->step() + b->step() == 0 ? quiet + 1 : 0;
    }

    /// Step both until `done()`, within a bound that no test comes near.
    template <typename Done>
    static bool until(const TransportPtr& a, const TransportPtr& b, Done&& done) {
        for (int rounds = 0; rounds < 100000 && !done(); ++rounds) {
            a->step();
            b->step();
        }
        return done();
    }

    std::string dir_;
    std::string path_;
};

/// A listener and a connector with one link between them, joined.
struct Joined {
    Joined(TransportPtr listenerIn, TransportPtr connectorIn, const std::string& name = "link")
        : listener(std::move(listenerIn))
        , connector(std::move(connectorIn))
        , atListener(std::make_shared<Recorder>())
        , atConnector(std::make_shared<Recorder>())
        , toConnector(listener->open(name, atListener))
        , toListener(connector->open(name, atConnector)) {
        connector->step();
        listener->step();
        connector->step();
        EXPECT_EQ(atListener->take(), Told{"up"});
        EXPECT_EQ(atConnector->take(), Told{"up"});
    }

    TransportPtr listener;
    TransportPtr connector;
    std::shared_ptr<Recorder> atListener;
    std::shared_ptr<Recorder> atConnector;
    ChannelPtr toConnector;   // the listener's end
    ChannelPtr toListener;    // the connector's end
};

// ─────────────────────────────────────────────────────────────────────────────
// Connections, the preamble and whole messages
// ─────────────────────────────────────────────────────────────────────────────

TEST_F(LocalSocket, AListenerThatStartsFirstAndAConnectorJoin) {
    const TransportPtr l = listener();
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    l->step();

    const TransportPtr c = connector();
    const auto atC = std::make_shared<Recorder>();
    const ChannelPtr cc = c->open("link", atC);
    EXPECT_FALSE(cc->send(bytesOf({1})));   // down until told up

    // The connector asks. Nothing is up until the listener has answered, and
    // the connector is not up until it has read the answer.
    EXPECT_EQ(c->step(), 0U);
    EXPECT_EQ(atC->told, Told{});
    EXPECT_EQ(l->step(), 1U);
    EXPECT_EQ(atL->take(), Told{"up"});
    EXPECT_EQ(atC->told, Told{});
    EXPECT_EQ(c->step(), 1U);
    EXPECT_EQ(atC->take(), Told{"up"});
    EXPECT_EQ(l->step() + c->step(), 0U);
}

TEST_F(LocalSocket, AConnectorThatStartsFirstJoinsOnceTheListenerIsThere) {
    const TransportPtr c = connector();
    const auto atC = std::make_shared<Recorder>();
    const ChannelPtr cc = c->open("link", atC);
    c->step();   // nothing listens: the attempt fails
    EXPECT_EQ(atC->told, Told{});

    const TransportPtr l = listener();
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);

    // No attempt before the interval has passed, and one when it has.
    c->step(kRetry - 1ns);
    l->step();
    c->step();
    EXPECT_EQ(atL->told, Told{});
    EXPECT_EQ(atC->told, Told{});

    c->step(1ns);
    l->step();
    c->step();
    EXPECT_EQ(atL->take(), Told{"up"});
    EXPECT_EQ(atC->take(), Told{"up"});
}

TEST_F(LocalSocket, MessagesArriveWholeAndInOrderAndNotBeforeTheStep) {
    Joined j(listener(), connector());
    EXPECT_TRUE(j.toListener->send(bytesOf({1, 2})));
    EXPECT_TRUE(j.toListener->send(bytesOf({})));
    EXPECT_TRUE(j.toConnector->send(bytesOf({9})));
    EXPECT_TRUE(j.toListener->send(bytesOf({3})));
    EXPECT_EQ(j.atListener->told, Told{});
    EXPECT_EQ(j.atConnector->told, Told{});

    EXPECT_EQ(j.listener->step(), 3U);
    EXPECT_EQ(j.atListener->take(), (Told{"1,2", "", "3"}));
    EXPECT_EQ(j.connector->step(), 1U);
    EXPECT_EQ(j.atConnector->take(), Told{"9"});
}

TEST_F(LocalSocket, LinksOnOnePathAreApart) {
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    std::vector<std::shared_ptr<Recorder>> atL;
    std::vector<std::shared_ptr<Recorder>> atC;
    std::vector<ChannelPtr> fromL;
    std::vector<ChannelPtr> fromC;
    for (const char* name : {"first", "second", "third"}) {
        atL.push_back(std::make_shared<Recorder>());
        atC.push_back(std::make_shared<Recorder>());
        fromL.push_back(l->open(name, atL.back()));
        fromC.push_back(c->open(name, atC.back()));
    }
    settle(c, l);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(atL[i]->take(), Told{"up"});
        EXPECT_EQ(atC[i]->take(), Told{"up"});
        EXPECT_TRUE(fromC[i]->send(bytesOf({i})));
        EXPECT_TRUE(fromL[i]->send(bytesOf({10 + i})));
    }
    settle(c, l);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(atL[i]->take(), Told{std::to_string(i)});
        EXPECT_EQ(atC[i]->take(), Told{std::to_string(10 + i)});
    }
}

TEST_F(LocalSocket, TheBytesOnTheSocketAreFixed) {
    // A hand-made connector: what it must send, and what it reads back.
    const TransportPtr l = listener();
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    const RawSocket raw = RawSocket::connectTo(path_);
    ASSERT_TRUE(raw.open());

    const Bytes ask = {std::byte{'F'}, std::byte{'W'}, std::byte{'D'}, std::byte{'L'}, std::byte{1}, std::byte{0},
                       std::byte{4},   std::byte{0},   std::byte{'l'}, std::byte{'i'}, std::byte{'n'}, std::byte{'k'}};
    EXPECT_EQ(askFor("link"), ask);
    raw.write(ask);
    l->step();
    EXPECT_EQ(atL->take(), Told{"up"});
    const Bytes joined = {std::byte{'F'}, std::byte{'W'}, std::byte{'D'}, std::byte{'L'},
                          std::byte{1},   std::byte{0},   std::byte{1}};
    EXPECT_EQ(raw.read(), joined);

    // A message is its length, low byte first, and its bytes.
    EXPECT_TRUE(lc->send(bytesOf({1, 2, 3})));
    EXPECT_EQ(raw.read(), bytesOf({3, 0, 0, 0, 1, 2, 3}));
    raw.write(bytesOf({2, 0, 0, 0, 9, 8, 0, 0, 0, 0}));
    l->step();
    EXPECT_EQ(atL->take(), (Told{"9,8", ""}));

    // One that arrives a byte at a time is still one message.
    for (const int byte : {2, 0, 0, 0, 7, 6}) {
        EXPECT_EQ(atL->told, Told{});
        raw.write(bytesOf({byte}));
        l->step();
    }
    EXPECT_EQ(atL->take(), Told{"7,6"});
}

TEST_F(LocalSocket, CloseTellsThePeerDownAndThisEndNothingAndANewOpenJoinsAgain) {
    Joined j(listener(), connector());
    j.toListener->close();
    EXPECT_FALSE(j.toListener->send(bytesOf({1})));
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atConnector->take(), Told{});
    EXPECT_EQ(j.atListener->take(), Told{"down"});
    EXPECT_FALSE(j.toConnector->send(bytesOf({1})));

    j.toListener = j.connector->open("link", j.atConnector);
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atConnector->take(), Told{"up"});
    EXPECT_EQ(j.atListener->take(), Told{"up"});

    // And the listener's end, the same.
    j.toConnector->close();
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atListener->take(), Told{});
    EXPECT_EQ(j.atConnector->take(), Told{"down"});
    j.toConnector = j.listener->open("link", j.atListener);
    j.connector->step(kRetry);   // the listener turned the connector away meanwhile
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atConnector->take(), Told{"up"});
    EXPECT_EQ(j.atListener->take(), Told{"up"});
    EXPECT_TRUE(j.toConnector->send(bytesOf({5})));
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atConnector->take(), Told{"5"});
}

TEST_F(LocalSocket, AnEndWhoseChannelOrHandlerIsDestroyedHasClosed) {
    Joined j(listener(), connector());
    j.toListener.reset();
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atListener->take(), Told{"down"});
    EXPECT_EQ(j.atConnector->take(), Told{});

    j.toListener = j.connector->open("link", j.atConnector);
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atListener->take(), Told{"up"});
    EXPECT_EQ(j.atConnector->take(), Told{"up"});

    j.atConnector.reset();
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atListener->take(), Told{"down"});
    EXPECT_FALSE(j.toListener->send(bytesOf({1})));
}

TEST_F(LocalSocket, APeerThatLeavesAndComesBackTakesItsPlaceInOneStepOfTheListener) {
    // The listener has not stepped since: the last message, the close behind it
    // and the new connection are all waiting. It reads the old connection to
    // its end before it answers the new one, so the peer is not turned away
    // from its own place.
    Joined j(listener(), connector());
    EXPECT_TRUE(j.toListener->send(bytesOf({5})));
    j.toListener->close();
    j.toListener = j.connector->open("link", j.atConnector);
    j.connector->step();

    j.listener->step();
    EXPECT_EQ(j.atListener->take(), (Told{"5", "down", "up"}));
    j.connector->step();
    EXPECT_EQ(j.atConnector->take(), Told{"up"});
}

/// Closes its channel and opens the link again from inside onMessage(), as a
/// link whose queue overflowed does.
class Bouncer : public Recorder, public std::enable_shared_from_this<Bouncer> {
public:
    void onMessage(IChannel& from, const ByteSpan message) override {
        Recorder::onMessage(from, message);
        from.close();
        channel = transport->open("link", shared_from_this());
    }

    TransportPtr transport;
    ChannelPtr channel;
};

TEST_F(LocalSocket, AnEndThatClosesAndOpensInsideAMessageJoinsAgain) {
    for (const bool bouncerListens : {false, true}) {
        SCOPED_TRACE(bouncerListens ? "the listener bounces" : "the connector bounces");
        const TransportPtr l = listener();
        const TransportPtr c = connector();
        const auto bouncer = std::make_shared<Bouncer>();
        const auto other = std::make_shared<Recorder>();
        bouncer->transport = bouncerListens ? l : c;
        bouncer->channel = bouncer->transport->open("link", bouncer);
        const ChannelPtr otherEnd = (bouncerListens ? c : l)->open("link", other);
        settle(c, l);
        EXPECT_EQ(bouncer->take(), Told{"up"});
        EXPECT_EQ(other->take(), Told{"up"});

        EXPECT_TRUE(otherEnd->send(bytesOf({4})));
        settle(c, l);
        c->step(kRetry);
        settle(c, l);
        EXPECT_EQ(bouncer->take(), (Told{"4", "up"}));
        EXPECT_EQ(other->take(), (Told{"down", "up"}));
        bouncer->transport.reset();
        bouncer->channel.reset();
    }
}

TEST_F(LocalSocket, OpenRefusesANullHandlerAndANameItHasOpen) {
    const TransportPtr c = connector();
    EXPECT_THROW(c->open("link", nullptr), std::invalid_argument);
    const auto handler = std::make_shared<Recorder>();
    const ChannelPtr first = c->open("link", handler);
    try {
        c->open("link", handler);
        FAIL() << "the name opened twice";
    } catch (const std::logic_error& e) {
        EXPECT_STREQ(e.what(), "LocalSocketTransport::open('link'): this transport already has the link open");
    }
    EXPECT_THROW(c->open(std::string(65536, 'x'), handler), std::invalid_argument);
    first->close();
    EXPECT_NE(c->open("link", handler), nullptr);
}

TEST_F(LocalSocket, AnExceptionFromAHandlerLeavesThroughStepAndTheCallCountsAsMade) {
    struct Thrower : Recorder {
        void onMessage(IChannel& from, const ByteSpan message) override {
            Recorder::onMessage(from, message);
            if (message.size() == 1) throw std::runtime_error("from the handler");
        }
    };
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    const auto thrower = std::make_shared<Thrower>();
    const auto other = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", thrower);
    const ChannelPtr cc = c->open("link", other);
    settle(c, l);
    thrower->take();

    EXPECT_TRUE(cc->send(bytesOf({1})));
    EXPECT_TRUE(cc->send(bytesOf({2, 3})));
    EXPECT_THROW(l->step(), std::runtime_error);
    EXPECT_EQ(thrower->take(), Told{"1"});
    EXPECT_EQ(l->step(), 1U);
    EXPECT_EQ(thrower->take(), Told{"2,3"});
}

TEST_F(LocalSocket, StepRefusesTimeThatGoesBackAndDoesNothingInsideAStep) {
    struct Stepper : Recorder {
        void onUp(IChannel& channel) override {
            Recorder::onUp(channel);
            inside = transport->step();
        }
        LocalSocketTransport* transport = nullptr;
        std::size_t inside = 99;
    };
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    EXPECT_THROW(c->step(-1ns), std::invalid_argument);
    const auto stepper = std::make_shared<Stepper>();
    stepper->transport = l.get();
    const auto other = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", stepper);
    const ChannelPtr cc = c->open("link", other);
    settle(c, l);
    EXPECT_EQ(stepper->take(), Told{"up"});
    EXPECT_EQ(stepper->inside, 0U);
}

// ─────────────────────────────────────────────────────────────────────────────
// Room, bounds and a peer that stops reading
// ─────────────────────────────────────────────────────────────────────────────

TEST_F(LocalSocket, ASendIsRefusedWhenThereIsNoRoomAndWritableFollowsThePeersRead) {
    Joined j(listener(), connector());
    // Until the socket takes no more. The peer is not stepped, so it reads
    // nothing.
    std::vector<Bytes> sent;
    for (unsigned i = 0; i < 100000; ++i) {
        Bytes message = pattern(1000, i);
        if (!j.toListener->send(message)) break;
        sent.push_back(std::move(message));
    }
    ASSERT_GT(sent.size(), 1U);
    ASSERT_LT(sent.size(), 100000U);
    EXPECT_FALSE(j.toListener->send(pattern(1000, 0)));

    // No room yet: nothing is told. Then the peer reads, and writable follows.
    EXPECT_EQ(j.connector->step(), 0U);
    EXPECT_EQ(j.atConnector->told, Told{});
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atConnector->take(), Told{"writable"});
    EXPECT_TRUE(j.atListener->messages == sent);   // each taken message once, in order
    EXPECT_TRUE(j.toListener->send(bytesOf({1})));

    // Told once: a step with nothing refused tells nothing.
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atConnector->take(), Told{});
}

TEST_F(LocalSocket, AMessageLargerThanTheSocketsBufferIsTakenAndArrivesWhole) {
    Joined j(listener(), connector());
    const Bytes large = pattern(std::size_t{1} << 20U, 7);
    EXPECT_TRUE(j.toListener->send(large));
    // The socket took a part, and the transport holds the rest: nothing more is
    // taken until that has gone.
    EXPECT_FALSE(j.toListener->send(bytesOf({1})));
    EXPECT_EQ(j.atListener->told, Told{});

    ASSERT_TRUE(until(j.connector, j.listener, [&] { return !j.atListener->messages.empty(); }));
    EXPECT_TRUE(j.atListener->messages[0] == large);
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atConnector->take(), Told{"writable"});
    EXPECT_TRUE(j.toListener->send(bytesOf({1})));
    EXPECT_TRUE(j.toListener->send(bytesOf({})));
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atListener->take(), (Told{"[1048576]", "1", ""}));
}

TEST_F(LocalSocket, ASendOverTheBoundThrowsAndNamesTheLinkTheSizeAndTheBound) {
    LocalSocketOptions o = options();
    o.maxMessageBytes = 16;
    Joined j(listener(), connector(o));
    EXPECT_TRUE(j.toListener->send(pattern(16, 0)));
    try {
        j.toListener->send(pattern(17, 0));
        FAIL() << "a message over the bound was taken";
    } catch (const std::length_error& e) {
        EXPECT_STREQ(e.what(), "LocalSocketTransport: a message of 17 bytes for link 'link' is over "
                               "LocalSocketOptions::maxMessageBytes, 16");
    }
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atListener->take(), Told{"[16]"});
}

TEST_F(LocalSocket, ALengthOverTheBoundClosesTheConnectionBeforeTheMessageIsRead) {
    const LogCapture log;
    LocalSocketOptions o = options();
    o.maxMessageBytes = 16;
    const TransportPtr l = listener(o);
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    const RawSocket raw = RawSocket::connectTo(path_);
    raw.write(askFor("link"));
    l->step();
    EXPECT_EQ(atL->take(), Told{"up"});
    raw.read();

    // A length of 4 GiB less one, and the first bytes of what it announces.
    raw.write(bytesOf({0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3}));
    l->step();
    EXPECT_EQ(atL->take(), Told{"down"});
    EXPECT_TRUE(raw.peerClosed());
    EXPECT_EQ(log.count(LogCapture::Level::warn, "announced a message of 4294967295 bytes"), 1U) << log.text();
}

TEST_F(LocalSocket, APeerThatStopsReadingIsDownAfterTheStallTimeoutAndJoinsAgainWhenItReads) {
    const LogCapture log;
    Joined j(listener(), connector());
    unsigned sent = 0;
    while (j.toListener->send(pattern(1000, sent))) ++sent;
    j.atConnector->take();

    j.connector->step();              // bytes are waiting: the time is counted from here
    j.connector->step(kStall - 1ns);
    EXPECT_EQ(j.atConnector->told, Told{});
    j.connector->step(1ns);
    EXPECT_EQ(j.atConnector->take(), Told{"down"});
    EXPECT_FALSE(j.toListener->send(bytesOf({1})));
    EXPECT_EQ(log.count(LogCapture::Level::warn, "took no bytes for stallTimeout"), 1U) << log.text();

    // The connector has connected again and waits for an answer. Once the
    // listener steps it reads what was sent, finds the old connection closed
    // and takes the new one.
    j.connector->step(kStall);
    EXPECT_EQ(j.atConnector->told, Told{});
    settle(j.listener, j.connector);
    EXPECT_EQ(j.atConnector->take(), Told{"up"});
    const Told atListener = j.atListener->take();
    ASSERT_GE(atListener.size(), 2U);
    EXPECT_EQ(atListener[atListener.size() - 2], "down");
    EXPECT_EQ(atListener.back(), "up");
}

TEST_F(LocalSocket, APeerThatReadsSlowlyIsNotDown) {
    // The listener reads at every step, so bytes move and the time starts again.
    Joined j(listener(), connector());
    const Bytes large = pattern(std::size_t{1} << 20U, 3);
    EXPECT_TRUE(j.toListener->send(large));
    int steps = 0;
    while (j.atListener->messages.empty() && steps < 100000) {
        j.connector->step(kStall - 1ns);
        j.listener->step();
        ++steps;
    }
    EXPECT_GT(steps, 2);
    ASSERT_EQ(j.atListener->messages.size(), 1U);
    EXPECT_TRUE(j.atListener->messages[0] == large);
    // No send() was refused meanwhile, so there is nobody to tell of room.
    j.connector->step();
    EXPECT_EQ(j.atConnector->take(), Told{});
}

TEST_F(LocalSocket, AStallTimeoutOfNeverNeverCloses) {
    LocalSocketOptions o = options();
    o.stallTimeout = LocalSocketOptions::never;
    Joined j(listener(), connector(o));
    unsigned sent = 0;
    while (j.toListener->send(pattern(1000, sent))) ++sent;
    j.connector->step();
    j.connector->step(std::chrono::hours(24 * 365));
    EXPECT_EQ(j.atConnector->take(), Told{});
}

TEST_F(LocalSocket, AnOptionThatIsRequiredAndUnsetThrowsAndNamesIt) {
    const auto message = [&](const LocalSocketOptions& o, const bool listens) -> std::string {
        try {
            if (listens) {
                listener(o);
            } else {
                connector(o);
            }
        } catch (const std::invalid_argument& e) {
            return e.what();
        }
        return "did not throw";
    };
    LocalSocketOptions noRetry = options();
    noRetry.retryInterval.reset();
    EXPECT_EQ(message(noRetry, true), "LocalSocketTransport::listen: LocalSocketOptions::retryInterval is not set: "
                                      "give how often an end that is down tries again");
    LocalSocketOptions noStall = options();
    noStall.stallTimeout.reset();
    EXPECT_EQ(message(noStall, false),
              "LocalSocketTransport::connect: LocalSocketOptions::stallTimeout is not set: give how long a peer may "
              "leave bytes waiting, or LocalSocketOptions::never");
    LocalSocketOptions zero = options();
    zero.retryInterval = 0ns;
    EXPECT_EQ(message(zero, false),
              "LocalSocketTransport::connect: LocalSocketOptions::retryInterval must be more than zero");
    LocalSocketOptions noBound = options();
    noBound.maxMessageBytes = 0;
    EXPECT_NE(message(noBound, false).find("maxMessageBytes must be from 1 to 4294967295"), std::string::npos);
    // A listener that threw holds nothing: the path is free.
    EXPECT_NE(listener(), nullptr);
}

TEST_F(LocalSocket, AWarmSendAndReceiveAllocateNothing) {
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    const auto atL = std::make_shared<Counter>();
    const auto atC = std::make_shared<Counter>();
    const ChannelPtr lc = l->open("link", atL);
    const ChannelPtr cc = c->open("link", atC);
    settle(c, l);
    const Bytes small = pattern(64, 1);
    const Bytes large = pattern(200000, 2);   // more than a socket's buffer: the copy path
    const auto round = [&] {
        for (int i = 0; i < 50; ++i) {
            if (!cc->send(small) || !lc->send(small)) return false;
            c->step();
            l->step();
        }
        const std::size_t whole = atL->bytes + large.size();
        if (!cc->send(large)) return false;
        for (int i = 0; i < 100000 && atL->bytes != whole; ++i) {
            c->step();
            l->step();
        }
        c->step();
        return atL->bytes == whole;
    };
    ASSERT_TRUE(round());   // warms the buffers
    const std::size_t before = atL->bytes;
    bool ok = false;
    const long allocations = allocation_counter::allocations_during([&] { ok = round(); });
    EXPECT_TRUE(ok);
    EXPECT_EQ(atL->bytes - before, 50 * small.size() + large.size());
    EXPECT_EQ(atL->messages, 102);
    EXPECT_EQ(atC->messages, 100);
    EXPECT_EQ(allocations, 0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Paths, strangers and retries
// ─────────────────────────────────────────────────────────────────────────────

TEST_F(LocalSocket, ASocketFileLeftByAListenerThatHasGoneIsTakenOver) {
    {
        const RawSocket stale = RawSocket::listenAt(path_);
        ASSERT_TRUE(stale.open());
    }
    ASSERT_TRUE(std::filesystem::exists(path_));
    ASSERT_FALSE(RawSocket::connectTo(path_).open());   // nothing listens there
    Joined j(listener(), connector());
    EXPECT_TRUE(j.toListener->send(bytesOf({1})));
    j.listener->step();
    EXPECT_EQ(j.atListener->take(), Told{"1"});
}

TEST_F(LocalSocket, ASecondListenerThrowsAndTheFirstStillWorks) {
    Joined j(listener(), connector());
    try {
        listener();
        FAIL() << "a second listener took the path";
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(std::string(e.what()), "LocalSocketTransport::listen('" + path_ + "'): another listener holds '"
                                             + path_ + ".lock'");
    }
    EXPECT_TRUE(std::filesystem::exists(path_));
    EXPECT_TRUE(j.toListener->send(bytesOf({1})));
    j.listener->step();
    EXPECT_EQ(j.atListener->take(), Told{"1"});
    // A new connection still finds it.
    const auto more = std::make_shared<Recorder>();
    const auto moreAtL = std::make_shared<Recorder>();
    const ChannelPtr a = j.listener->open("more", moreAtL);
    const ChannelPtr b = j.connector->open("more", more);
    settle(j.connector, j.listener);
    EXPECT_EQ(more->take(), Told{"up"});
}

TEST_F(LocalSocket, APathTooLongForASocketThrowsWithTheLimit) {
    const std::size_t limit = LocalSocketTransport::maxPathBytes();
    const std::string tooLong = dir_ + "/" + std::string(limit - dir_.size(), 'x');   // one byte over
    ASSERT_EQ(tooLong.size(), limit + 1);
    for (const bool listens : {true, false}) {
        try {
            if (listens) {
                LocalSocketTransport::listen(tooLong, options());
            } else {
                LocalSocketTransport::connect(tooLong, options());
            }
            FAIL() << "a path over the limit was taken";
        } catch (const std::invalid_argument& e) {
            const std::string expected = "the path is " + std::to_string(limit + 1)
                                         + " bytes, and a socket's path is at most " + std::to_string(limit)
                                         + " on this platform";
            EXPECT_NE(std::string(e.what()).find(expected), std::string::npos) << e.what();
        }
    }
    EXPECT_FALSE(std::filesystem::exists(tooLong + ".lock"));
    EXPECT_THROW(LocalSocketTransport::connect("", options()), std::invalid_argument);
}

TEST_F(LocalSocket, AListenerThatGoesTellsEveryConnectorsEndDownAndTheNextOneJoinsThem) {
    TransportPtr l = listener();
    const TransportPtr c = connector();
    const auto atL = std::make_shared<Recorder>();
    const auto first = std::make_shared<Recorder>();
    const auto second = std::make_shared<Recorder>();
    ChannelPtr l1 = l->open("first", atL);
    ChannelPtr l2 = l->open("second", atL);
    const ChannelPtr c1 = c->open("first", first);
    const ChannelPtr c2 = c->open("second", second);
    settle(c, l);
    EXPECT_EQ(first->take(), Told{"up"});
    EXPECT_EQ(second->take(), Told{"up"});

    l.reset();
    EXPECT_FALSE(std::filesystem::exists(path_));
    EXPECT_TRUE(std::filesystem::exists(path_ + ".lock"));
    EXPECT_FALSE(l1->send(bytesOf({1})));   // a channel of a transport that has gone
    c->step();
    EXPECT_EQ(first->take(), Told{"down"});
    EXPECT_EQ(second->take(), Told{"down"});
    EXPECT_FALSE(c1->send(bytesOf({1})));

    l = listener();
    l1 = l->open("first", atL);
    l2 = l->open("second", atL);
    atL->take();
    c->step(kRetry - 1ns);
    l->step();
    EXPECT_EQ(atL->told, Told{});
    c->step(1ns);
    settle(c, l);
    EXPECT_EQ(first->take(), Told{"up"});
    EXPECT_EQ(second->take(), Told{"up"});
    EXPECT_EQ(atL->take(), (Told{"up", "up"}));
}

TEST_F(LocalSocket, ANameTheListenerHasNotOpenedStaysDownAndJoinsOnceItHas) {
    const LogCapture log;
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    const auto atC = std::make_shared<Recorder>();
    const ChannelPtr cc = c->open("link", atC);
    for (int i = 0; i < 10; ++i) {
        c->step(kRetry);
        l->step();
        c->step();
    }
    EXPECT_EQ(atC->told, Told{});
    EXPECT_FALSE(cc->send(bytesOf({1})));
    EXPECT_EQ(log.count(LogCapture::Level::warn), 1U) << log.text();
    EXPECT_EQ(log.count(LogCapture::Level::warn,
                        "link 'link': the listener at '" + path_ + "' has no end open for this link"),
              1U)
        << log.text();

    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    c->step(kRetry);
    settle(c, l);
    EXPECT_EQ(atC->take(), Told{"up"});
    EXPECT_EQ(atL->take(), Told{"up"});
}

TEST_F(LocalSocket, ASecondPeerForAJoinedNameIsTurnedAwayAndTheFirstPairCarriesOn) {
    const LogCapture log;
    Joined j(listener(), connector());
    const TransportPtr second = connector();
    const auto atSecond = std::make_shared<Recorder>();
    const ChannelPtr sc = second->open("link", atSecond);
    for (int i = 0; i < 10; ++i) {
        second->step(kRetry);
        j.listener->step();
        second->step();
    }
    EXPECT_EQ(atSecond->told, Told{});
    EXPECT_EQ(j.atListener->told, Told{});
    EXPECT_EQ(log.count(LogCapture::Level::warn, "a second peer asked for the link, and was turned away"), 1U)
        << log.text();
    EXPECT_EQ(log.count(LogCapture::Level::warn, "already has a peer on this link"), 1U) << log.text();
    EXPECT_EQ(log.count(LogCapture::Level::warn), 2U) << log.text();

    EXPECT_TRUE(j.toListener->send(bytesOf({1})));
    EXPECT_TRUE(j.toConnector->send(bytesOf({2})));
    settle(j.connector, j.listener);
    EXPECT_EQ(j.atListener->take(), Told{"1"});
    EXPECT_EQ(j.atConnector->take(), Told{"2"});

    // The first leaves, and the second takes its place.
    j.toListener->close();
    j.connector->step();
    j.listener->step();
    EXPECT_EQ(j.atListener->take(), Told{"down"});
    second->step(kRetry);
    settle(second, j.listener);
    EXPECT_EQ(atSecond->take(), Told{"up"});
    EXPECT_EQ(j.atListener->take(), Told{"up"});
}

TEST_F(LocalSocket, APeerThatIsNotThisTransportIsClosedAndNoHandlerIsCalled) {
    const LogCapture log;
    const TransportPtr l = listener();
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    for (int i = 0; i < 10; ++i) {
        const RawSocket raw = RawSocket::connectTo(path_);
        ASSERT_TRUE(raw.open());
        raw.write(textOf(i % 2 == 0 ? "GET / HTTP/1.1\r\n" : "FW?"));
        l->step();
        EXPECT_TRUE(raw.peerClosed());
    }
    EXPECT_EQ(atL->told, Told{});
    EXPECT_EQ(log.count(LogCapture::Level::warn, "sent bytes that are not this transport's"), 1U) << log.text();
    EXPECT_EQ(log.count(LogCapture::Level::warn), 1U) << log.text();
}

TEST_F(LocalSocket, APeerOfAnotherTransportVersionIsToldSoAndClosed) {
    const LogCapture log;
    const TransportPtr l = listener();
    const auto atL = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    for (int i = 0; i < 10; ++i) {
        const RawSocket raw = RawSocket::connectTo(path_);
        raw.write(askFor("link", 2));
        l->step();
        bool closed = false;
        EXPECT_EQ(raw.read(&closed), answerOf(4));
        EXPECT_TRUE(closed);
    }
    EXPECT_EQ(atL->told, Told{});
    EXPECT_EQ(log.count(LogCapture::Level::warn, "speaks transport version 2, this end speaks 1"), 1U) << log.text();
    EXPECT_EQ(log.count(LogCapture::Level::warn), 1U) << log.text();
}

TEST_F(LocalSocket, AConnectorThatMeetsAnotherVersionOrAStrangerStaysDown) {
    struct Case {
        Bytes answer;
        std::string logged;
    };
    const std::vector<Case> cases = {
        {answerOf(1, 2), "speaks transport version 2, and this end speaks 1"},
        {answerOf(4), "does not speak transport version 1"},
        {textOf("HTTP/1.1 400"), "is not this transport"},
        {answerOf(9), "answered 9, which is no answer"},
        {{}, "closed the connection without an answer"},
    };
    for (const Case& given : cases) {
        SCOPED_TRACE(given.logged);
        const LogCapture log;
        const RawSocket raw = RawSocket::listenAt(path_);
        ASSERT_TRUE(raw.open());
        const TransportPtr c = connector();
        const auto atC = std::make_shared<Recorder>();
        const ChannelPtr cc = c->open("link", atC);
        for (int i = 0; i < 10; ++i) {
            c->step(kRetry);
            {
                const RawSocket peer = raw.accept();
                ASSERT_TRUE(peer.open());
                EXPECT_EQ(peer.read(), askFor("link"));
                if (!given.answer.empty()) peer.write(given.answer);
                c->step();
            }
            c->step();
        }
        EXPECT_EQ(atC->told, Told{});
        EXPECT_EQ(log.count(LogCapture::Level::warn, given.logged), 1U) << log.text();
        EXPECT_EQ(log.count(LogCapture::Level::warn), 1U) << log.text();
        std::filesystem::remove(path_);
    }
}

TEST_F(LocalSocket, AConnectionThatNeverNamesItsLinkIsClosedAfterTheStallTimeout) {
    const TransportPtr l = listener();
    const RawSocket raw = RawSocket::connectTo(path_);
    raw.write(textOf("FWDL"));
    l->step();
    l->step(kStall - 1ns);
    EXPECT_FALSE(raw.peerClosed());
    l->step(1ns);
    EXPECT_TRUE(raw.peerClosed());
}

TEST_F(LocalSocket, AConnectorWithNoListenerSaysSoOnceAndNotAsAWarning) {
    const LogCapture log;
    const TransportPtr c = connector();
    const auto atC = std::make_shared<Recorder>();
    const ChannelPtr cc = c->open("link", atC);
    for (int i = 0; i < 10; ++i) c->step(kRetry);
    EXPECT_EQ(log.count(LogCapture::Level::info, "link 'link': cannot connect to '" + path_ + "'"), 1U) << log.text();
    EXPECT_EQ(log.countFrom(LogCapture::Level::warn), 0U) << log.text();
}

TEST_F(LocalSocket, AListenerThatCannotAcceptSaysSoOnceAndLooksAgainAfterTheInterval) {
    const LogCapture log;
    const TransportPtr l = listener();
    const TransportPtr c = connector();
    const auto atL = std::make_shared<Recorder>();
    const auto atC = std::make_shared<Recorder>();
    const ChannelPtr lc = l->open("link", atL);
    const ChannelPtr cc = c->open("link", atC);
    c->step();   // connected, and waiting in the listener's queue

    // No descriptor is left for the listener: the lowest free one is the limit.
    rlimit before{};
    ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &before), 0);
    const int lowestFree = ::dup(0);
    ASSERT_GE(lowestFree, 0);
    ::close(lowestFree);
    rlimit none = before;
    none.rlim_cur = static_cast<rlim_t>(lowestFree);
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &none), 0);
    l->step();
    l->step();
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &before), 0);
    EXPECT_EQ(atL->told, Told{});
    EXPECT_EQ(log.count(LogCapture::Level::warn, "cannot accept a connection"), 1U) << log.text();

    // The listener does not look again before the interval. Whether the
    // connection it could not take is still in its queue is the kernel's choice
    // (Linux keeps it, macOS drops it), so the connector is given its interval
    // too: either way the two join.
    l->step(kRetry - 1ns);
    c->step();
    EXPECT_EQ(atL->told, Told{});
    EXPECT_EQ(atC->told, Told{});
    l->step(1ns);
    c->step(kRetry);
    l->step();
    c->step();
    EXPECT_EQ(atL->take(), Told{"up"});
    EXPECT_EQ(atC->take(), Told{"up"});
}

// ─────────────────────────────────────────────────────────────────────────────
// A thread of its own
//
// No test below reads a clock or sleeps. Each waits on a promise that a handler
// keeps on its transport's thread, so a test ends when the thing has happened
// and hangs if it never does. retryInterval is short only so that a test whose
// two ends start in the unlucky order is not slow: nothing asserts on it.
// ─────────────────────────────────────────────────────────────────────────────

class LocalSocketThread : public LocalSocket {
protected:
    static LocalSocketOptions threaded() {
        LocalSocketOptions o;
        o.retryInterval = 1ms;
        o.stallTimeout = LocalSocketOptions::never;
        return o;
    }
};

Bytes numberAsBytes(const std::uint32_t value) {
    return bytesOf({static_cast<int>(value & 0xFFU), static_cast<int>((value >> 8U) & 0xFFU),
                    static_cast<int>((value >> 16U) & 0xFFU), static_cast<int>((value >> 24U) & 0xFFU)});
}

std::uint32_t numberOf(const ByteSpan bytes) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < bytes.size() && i < 4; ++i) value |= std::to_integer<std::uint32_t>(bytes[i]) << (8U * i);
    return value;
}

/// Answers each number with the next, until one reaches `last`.
class Player : public dag::remote::IChannelHandler {
public:
    Player(const std::uint32_t last, const bool serves) : last_(last), serves_(serves) {}

    void onUp(IChannel& channel) override {
        if (serves_) offer(channel, 0);
    }
    void onMessage(IChannel& channel, const ByteSpan message) override {
        ++received;
        const std::uint32_t value = numberOf(message);
        if (value >= last_) {
            done.set_value(value);
            return;
        }
        offer(channel, value + 1);
    }
    void onWritable(IChannel& channel) override {
        if (waiting_) offer(channel, *waiting_);
    }
    void onDown() override { ++downs; }

    std::atomic<int> received{0};
    std::atomic<int> downs{0};
    std::promise<std::uint32_t> done;

private:
    void offer(IChannel& channel, const std::uint32_t value) {
        waiting_ = channel.send(numberAsBytes(value)) ? std::nullopt : std::optional<std::uint32_t>(value);
    }

    std::uint32_t last_;
    bool serves_;
    std::optional<std::uint32_t> waiting_;
};

TEST_F(LocalSocketThread, TwoTransportsWithThreadsPassAValueBackAndForth) {
    const TransportPtr l = listener(threaded());
    const TransportPtr c = connector(threaded());
    const auto atL = std::make_shared<Player>(501, false);
    const auto atC = std::make_shared<Player>(501, true);
    const ChannelPtr lc = l->open("link", atL);
    const ChannelPtr cc = c->open("link", atC);

    EXPECT_EQ(atC->done.get_future().get(), 501U);
    EXPECT_EQ(atC->received.load(), 251);
    EXPECT_EQ(atL->received.load(), 251);
    EXPECT_EQ(atL->downs.load() + atC->downs.load(), 0);
    EXPECT_THROW(l->step(), std::logic_error);
}

TEST_F(LocalSocketThread, LinksOnOnePathEachPassTheirOwnValuesAtOnce) {
    // Three links on one pair of transports, all busy at once: each thread is
    // woken for one connection while the others have nothing, or something.
    const TransportPtr l = listener(threaded());
    const TransportPtr c = connector(threaded());
    std::vector<std::shared_ptr<Player>> atL;
    std::vector<std::shared_ptr<Player>> atC;
    std::vector<ChannelPtr> channels;
    for (const char* name : {"first", "second", "third"}) {
        atL.push_back(std::make_shared<Player>(301, false));
        atC.push_back(std::make_shared<Player>(301, true));
        channels.push_back(l->open(name, atL.back()));
        channels.push_back(c->open(name, atC.back()));
    }
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(atC[i]->done.get_future().get(), 301U);
        EXPECT_EQ(atC[i]->received.load(), 151);
        EXPECT_EQ(atL[i]->received.load(), 151);
    }
}

/// Says when it is up, when it is down and when it has room.
class Signals : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override {
        if (ups++ == 0) up.set_value();
    }
    void onMessage(IChannel&, ByteSpan) override {}
    void onWritable(IChannel&) override { room.release(); }
    void onDown() override {
        if (downs++ == 0) down.set_value();
    }

    std::atomic<int> ups{0};
    std::atomic<int> downs{0};
    std::promise<void> up;
    std::promise<void> down;
    std::counting_semaphore<> room{0};
};

/// Checks that message `i` is pattern(size, i), and says when `expected` have come.
class Sink : public dag::remote::IChannelHandler {
public:
    Sink(const std::size_t size, const unsigned expected) : size_(size), expected_(expected) {}

    void onUp(IChannel&) override {}
    void onMessage(IChannel&, const ByteSpan message) override {
        const Bytes wanted = pattern(size_, count_);
        if (message.size() != wanted.size() || !std::equal(message.begin(), message.end(), wanted.begin())) ++wrong;
        if (++count_ == expected_) all.set_value();
    }
    void onWritable(IChannel&) override {}
    void onDown() override {}

    std::atomic<int> wrong{0};
    std::promise<void> all;

private:
    std::size_t size_;
    unsigned expected_;
    unsigned count_ = 0;
};

TEST_F(LocalSocketThread, SendsFromAnotherThreadAreRefusedForRoomAndGoOnWhenToldOfIt) {
    // Each message is several times the socket's buffer, so every send() leaves
    // a rest with the transport and the next is refused until its thread has
    // written it: the pipe that wakes the thread and onWritable are both on the path.
    constexpr std::size_t kSize = 20000;
    constexpr unsigned kMessages = 200;
    LocalSocketOptions small = threaded();
    small.sendBufferBytes = 4096;
    const TransportPtr l = listener(threaded());
    const TransportPtr c = connector(small);
    const auto sink = std::make_shared<Sink>(kSize, kMessages);
    const auto source = std::make_shared<Signals>();
    const ChannelPtr lc = l->open("link", sink);
    const ChannelPtr cc = c->open("link", source);
    source->up.get_future().get();

    long refused = 0;
    for (unsigned i = 0; i < kMessages; ++i) {
        const Bytes message = pattern(kSize, i);
        while (!cc->send(message)) {
            ++refused;
            source->room.acquire();
        }
    }
    sink->all.get_future().get();
    EXPECT_EQ(sink->wrong.load(), 0);
    EXPECT_GT(refused, 0);
    EXPECT_EQ(source->downs.load(), 0);
}

TEST_F(LocalSocketThread, ATransportThatIsDestroyedEndsItsThreadAndItsPeerIsToldDown) {
    TransportPtr l = listener(threaded());
    const TransportPtr c = connector(threaded());
    const auto atL = std::make_shared<Signals>();
    const auto atC = std::make_shared<Signals>();
    const ChannelPtr lc = l->open("link", atL);
    const ChannelPtr cc = c->open("link", atC);
    atC->up.get_future().get();
    atL->up.get_future().get();
    for (unsigned i = 0; i < 50; ++i) cc->send(pattern(1000, i));   // some of it still on its way

    l.reset();   // joins the listener's thread
    atC->down.get_future().get();
    EXPECT_FALSE(lc->send(bytesOf({1})));
    EXPECT_EQ(atL->downs.load(), 0);   // the ends of a transport that has gone are told nothing more
}

/// Holds the last reference to its transport, and lets go of it in onMessage().
class Leaver : public Signals {
public:
    void onMessage(IChannel&, ByteSpan) override {
        self.reset();
        left.set_value();
    }

    TransportPtr self;
    std::promise<void> left;
};

TEST_F(LocalSocketThread, ATransportLetGoOfInsideAHandlersCallDoesNotWaitForItself) {
    const auto leaver = std::make_shared<Leaver>();
    const TransportPtr c = connector(threaded());
    const auto atC = std::make_shared<Signals>();
    ChannelPtr lc;
    {
        TransportPtr l = listener(threaded());
        lc = l->open("link", leaver);
        leaver->self = std::move(l);
    }
    const ChannelPtr cc = c->open("link", atC);
    atC->up.get_future().get();
    EXPECT_TRUE(cc->send(bytesOf({1})));

    leaver->left.get_future().get();
    atC->down.get_future().get();   // the listener's sockets closed with it
    EXPECT_EQ(leaver->self, nullptr);
    EXPECT_FALSE(lc->send(bytesOf({1})));
}

TEST_F(LocalSocketThread, AHandlerThatThrowsIsLoggedAndItsEndIsToldDownAndJoinsAgain) {
    struct Thrower : dag::remote::IChannelHandler {
        void onUp(IChannel&) override {
            if (++ups == 2) again.set_value();
        }
        void onMessage(IChannel&, ByteSpan) override { throw std::runtime_error("from the handler"); }
        void onWritable(IChannel&) override {}
        void onDown() override {
            if (++downs == 1) down.set_value();
        }
        std::atomic<int> ups{0};
        std::atomic<int> downs{0};
        std::promise<void> down;
        std::promise<void> again;
    };
    const LogCapture log;
    {
        const TransportPtr l = listener(threaded());
        const TransportPtr c = connector(threaded());
        const auto thrower = std::make_shared<Thrower>();
        const auto atC = std::make_shared<Signals>();
        const ChannelPtr lc = l->open("link", thrower);
        const ChannelPtr cc = c->open("link", atC);
        atC->up.get_future().get();
        EXPECT_TRUE(cc->send(bytesOf({1})));

        thrower->down.get_future().get();
        atC->down.get_future().get();
        thrower->again.get_future().get();   // the connector tried again, and the listener took it
    }
    EXPECT_EQ(log.count(LogCapture::Level::err,
                        "link 'link': its handler threw on the transport's thread, and its connection is closed and "
                        "tried again: from the handler"),
              1U)
        << log.text();
}

}  // namespace

#else  // no sockets here

TEST(LocalSocket, IsNotOnThisPlatform) { SUCCEED(); }

#endif

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
