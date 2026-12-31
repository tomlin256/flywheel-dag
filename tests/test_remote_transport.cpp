// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_transport.cpp — the transport contract, as InProcessTransport
// keeps it.
//
// Every test is one thread: a Held transport delivers nothing until pump(), so
// what a handler is told, and in what order, is the test's to decide.

#include <gtest/gtest.h>

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "allocation_counter.hpp"
#include "flywheel/dag_remote_transport.hpp"

namespace {

using dag::remote::Bytes;
using dag::remote::ByteSpan;
using dag::remote::ChannelPtr;
using dag::remote::IChannel;
using dag::remote::InProcessTransport;

Bytes bytesOf(std::initializer_list<int> values) {
    Bytes out;
    for (const int v : values) out.push_back(static_cast<std::byte>(v));
    return out;
}

/// Writes down what it is told: "up", "down", "writable", or a message's bytes
/// as decimal numbers ("1,2").
class Recorder : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override { told.emplace_back("up"); }
    void onMessage(IChannel&, const ByteSpan message) override {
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
    std::vector<std::string> take() { return std::exchange(told, {}); }

    std::vector<std::string> told;
};

using Told = std::vector<std::string>;

/// One link with a recorder on each end.
struct Pair {
    explicit Pair(const std::shared_ptr<InProcessTransport>& transport, const std::string& name = "link")
        : a(std::make_shared<Recorder>())
        , b(std::make_shared<Recorder>())
        , toB(transport->open(name, a))
        , toA(transport->open(name, b)) {}

    std::shared_ptr<Recorder> a;
    std::shared_ptr<Recorder> b;
    ChannelPtr toB;   // a's end
    ChannelPtr toA;   // b's end
};

TEST(InProcessTransport, TwoEndsThatOpenOneNameAreToldUpOnThePump) {
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    EXPECT_EQ(pair.a->told, Told{});
    EXPECT_EQ(pair.b->told, Told{});
    EXPECT_EQ(transport->pendingCount(), 2u);

    EXPECT_EQ(transport->pump(), 2u);
    EXPECT_EQ(pair.a->take(), Told{"up"});
    EXPECT_EQ(pair.b->take(), Told{"up"});
    EXPECT_EQ(transport->pump(), 0u);
}

TEST(InProcessTransport, ANameOpenedOnceStaysDown) {
    const auto transport = InProcessTransport::make();
    const auto alone = std::make_shared<Recorder>();
    const ChannelPtr channel = transport->open("link", alone);
    transport->pump();
    EXPECT_EQ(alone->told, Told{});
    EXPECT_FALSE(channel->send(bytesOf({1})));
    transport->pump();
    EXPECT_EQ(alone->told, Told{});
}

TEST(InProcessTransport, AThirdOpenOfANameThrows) {
    const auto transport = InProcessTransport::make();
    const Pair pair(transport);
    const auto third = std::make_shared<Recorder>();
    try {
        transport->open("link", third);
        FAIL() << "a third end opened";
    } catch (const std::logic_error& e) {
        EXPECT_STREQ(e.what(), "InProcessTransport::open('link'): both ends are already open");
    }
    EXPECT_THROW(transport->open("other", nullptr), std::invalid_argument);
}

TEST(InProcessTransport, MessagesArriveWholeAndInOrderOnThePumpAndNotBefore) {
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    transport->pump();
    pair.a->take();
    pair.b->take();

    EXPECT_TRUE(pair.toB->send(bytesOf({1, 2})));
    EXPECT_TRUE(pair.toB->send(bytesOf({})));
    EXPECT_TRUE(pair.toA->send(bytesOf({9})));
    EXPECT_TRUE(pair.toB->send(bytesOf({3})));
    EXPECT_EQ(pair.a->told, Told{});
    EXPECT_EQ(pair.b->told, Told{});

    EXPECT_EQ(transport->pump(), 4u);
    EXPECT_EQ(pair.b->take(), (Told{"1,2", "", "3"}));
    EXPECT_EQ(pair.a->take(), Told{"9"});
}

TEST(InProcessTransport, ASendMadeBeforeTheUpIsDeliveredAfterIt) {
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    EXPECT_TRUE(pair.toB->send(bytesOf({7})));
    transport->pump();
    EXPECT_EQ(pair.b->take(), (Told{"up", "7"}));
}

TEST(InProcessTransport, LinksAreApart) {
    const auto transport = InProcessTransport::make();
    Pair first(transport, "first");
    Pair second(transport, "second");
    transport->pump();
    first.b->take();
    second.b->take();
    first.toB->send(bytesOf({1}));
    second.toB->send(bytesOf({2}));
    transport->pump();
    EXPECT_EQ(first.b->take(), Told{"1"});
    EXPECT_EQ(second.b->take(), Told{"2"});
}

TEST(InProcessTransport, SeverTellsBothDownLosesWhatWasInFlightAndRestoreTellsBothUp) {
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    transport->pump();
    pair.a->take();
    pair.b->take();

    EXPECT_TRUE(pair.toB->send(bytesOf({1})));
    transport->sever("link");
    EXPECT_FALSE(pair.toB->send(bytesOf({2})));
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"down"});
    EXPECT_EQ(pair.b->take(), Told{"down"});

    transport->sever("link");   // already severed: nothing more
    EXPECT_EQ(transport->pump(), 0u);

    transport->restore("link");
    EXPECT_TRUE(pair.toB->send(bytesOf({3})));
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"up"});
    EXPECT_EQ(pair.b->take(), (Told{"up", "3"}));
}

TEST(InProcessTransport, AnEndIsToldUpAndDownInPairs) {
    // Joined and severed before anything was delivered: neither end was told up,
    // so neither is told down.
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    transport->sever("link");
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{});
    EXPECT_EQ(pair.b->take(), Told{});

    // Severed and restored between two pumps: down, then up.
    transport->restore("link");
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"up"});
    transport->sever("link");
    transport->restore("link");
    transport->pump();
    EXPECT_EQ(pair.a->take(), (Told{"down", "up"}));
    EXPECT_EQ(pair.b->take(), (Told{"up", "down", "up"}));
}

TEST(InProcessTransport, SeverAndRestoreOfANameNobodyOpenedThrow) {
    const auto transport = InProcessTransport::make();
    try {
        transport->sever("nowhere");
        FAIL() << "severed a link nobody opened";
    } catch (const std::invalid_argument& e) {
        EXPECT_STREQ(e.what(), "InProcessTransport::sever('nowhere'): no end has opened this link");
    }
    EXPECT_THROW(transport->restore("nowhere"), std::invalid_argument);
}

TEST(InProcessTransport, CloseTellsTheOtherEndDownAndAReopenTellsBothUp) {
    const auto transport = InProcessTransport::make();
    Pair pair(transport);
    transport->pump();
    pair.a->take();
    pair.b->take();

    pair.toA->close();   // b leaves
    EXPECT_FALSE(pair.toA->send(bytesOf({1})));
    EXPECT_FALSE(pair.toB->send(bytesOf({2})));
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"down"});
    EXPECT_EQ(pair.b->take(), Told{});

    const auto again = std::make_shared<Recorder>();
    const ChannelPtr reopened = transport->open("link", again);
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"up"});
    EXPECT_EQ(again->take(), Told{"up"});
    EXPECT_EQ(pair.b->take(), Told{});

    // The channel b closed is not the new end's.
    EXPECT_FALSE(pair.toA->send(bytesOf({3})));
    pair.toA->close();
    EXPECT_TRUE(reopened->send(bytesOf({4})));
    transport->pump();
    EXPECT_EQ(pair.a->take(), Told{"4"});
}

TEST(InProcessTransport, AnEndWhoseChannelOrHandlerIsGoneHasClosed) {
    const auto transport = InProcessTransport::make();
    {
        Pair pair(transport, "channel");
        transport->pump();
        pair.a->take();
        pair.toA.reset();   // b's channel
        transport->pump();
        EXPECT_EQ(pair.a->take(), Told{"down"});
    }
    {
        Pair pair(transport, "handler");
        transport->pump();
        pair.a->take();
        pair.b.reset();     // b's handler
        transport->pump();
        EXPECT_EQ(pair.a->take(), Told{"down"});
        EXPECT_FALSE(pair.toB->send(bytesOf({1})));
    }
}

TEST(InProcessTransport, SendIsRefusedAtCapacityAndWritableFollowsTheDrain) {
    const auto transport = InProcessTransport::make();
    EXPECT_THROW(transport->setCapacity(0), std::invalid_argument);
    transport->setCapacity(2);
    Pair pair(transport);
    transport->pump();
    pair.a->take();
    pair.b->take();

    EXPECT_TRUE(pair.toB->send(bytesOf({1})));
    EXPECT_TRUE(pair.toB->send(bytesOf({2})));
    EXPECT_FALSE(pair.toB->send(bytesOf({3})));
    EXPECT_TRUE(pair.toA->send(bytesOf({9})));   // the other way has its own room

    transport->pump();
    EXPECT_EQ(pair.b->take(), (Told{"1", "2"}));
    EXPECT_EQ(pair.a->take(), (Told{"9", "writable"}));

    // Told once, for the refusal there was, and not again.
    EXPECT_TRUE(pair.toB->send(bytesOf({3})));
    transport->pump();
    EXPECT_EQ(pair.b->take(), Told{"3"});
    EXPECT_EQ(pair.a->take(), Told{});
}

/// Answers each message with one a byte longer, up to three bytes.
class Echo : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel& channel) override {
        told.emplace_back("up");
        if (opens) channel.send(bytesOf({0}));
    }
    void onMessage(IChannel& channel, const ByteSpan message) override {
        EXPECT_FALSE(inCall) << "called again from inside a call";
        inCall = true;
        told.push_back(std::to_string(message.size()));
        if (message.size() < 3) {
            Bytes longer(message.begin(), message.end());
            longer.push_back(std::byte{0});
            channel.send(longer);
        }
        inCall = false;
    }
    void onWritable(IChannel&) override {}
    void onDown() override { told.emplace_back("down"); }

    bool opens = false;
    bool inCall = false;
    std::vector<std::string> told;
};

TEST(InProcessTransport, OnePumpDeliversWhatTheHandlersSendMeanwhile) {
    const auto transport = InProcessTransport::make();
    const auto a = std::make_shared<Echo>();
    const auto b = std::make_shared<Echo>();
    a->opens = true;
    const ChannelPtr toB = transport->open("link", a);
    const ChannelPtr toA = transport->open("link", b);
    transport->pump();
    EXPECT_EQ(b->told, (Told{"up", "1", "3"}));
    EXPECT_EQ(a->told, (Told{"up", "2"}));
    EXPECT_EQ(transport->pendingCount(), 0u);
}

TEST(InProcessTransport, ImmediateDeliversInsideTheCallAndNeverReentersAHandler) {
    const auto transport = InProcessTransport::make(InProcessTransport::Delivery::Immediate);
    const auto a = std::make_shared<Echo>();
    const auto b = std::make_shared<Echo>();
    a->opens = true;
    const ChannelPtr toB = transport->open("link", a);
    EXPECT_EQ(a->told, Told{});
    const ChannelPtr toA = transport->open("link", b);   // the whole exchange, before open() returns
    EXPECT_EQ(b->told, (Told{"up", "1", "3"}));
    EXPECT_EQ(a->told, (Told{"up", "2"}));

    transport->sever("link");
    EXPECT_EQ(a->told.back(), "down");
    EXPECT_EQ(b->told.back(), "down");
    EXPECT_EQ(transport->pump(), 0u);
}

/// Throws from its first message, and counts the rest.
class Thrower : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override {}
    void onMessage(IChannel&, const ByteSpan) override {
        if (++messages == 1) throw std::runtime_error("the handler's own");
    }
    void onWritable(IChannel&) override {}
    void onDown() override {}
    int messages = 0;
};

TEST(InProcessTransport, AHandlersExceptionLeavesThroughThePumpAndTheRestWaits) {
    const auto transport = InProcessTransport::make();
    const auto a = std::make_shared<Recorder>();
    const auto b = std::make_shared<Thrower>();
    const ChannelPtr toB = transport->open("link", a);
    const ChannelPtr toA = transport->open("link", b);
    transport->pump();
    toB->send(bytesOf({1}));
    toB->send(bytesOf({2}));

    EXPECT_THROW(transport->pump(), std::runtime_error);
    EXPECT_EQ(b->messages, 1);
    EXPECT_EQ(transport->pendingCount(), 1u);

    EXPECT_EQ(transport->pump(), 1u);   // the transport still drains
    EXPECT_EQ(b->messages, 2);
}

/// Counts, and keeps nothing: a handler that allocates would hide the transport's own count.
class Counter : public dag::remote::IChannelHandler {
public:
    void onUp(IChannel&) override {}
    void onMessage(IChannel&, const ByteSpan message) override { bytes += message.size(); }
    void onWritable(IChannel&) override {}
    void onDown() override {}
    std::size_t bytes = 0;
};

TEST(InProcessTransport, AWarmSendAndPumpAllocateNothing) {
    const auto transport = InProcessTransport::make();
    const auto a = std::make_shared<Counter>();
    const auto b = std::make_shared<Counter>();
    const ChannelPtr toB = transport->open("link", a);
    const ChannelPtr toA = transport->open("link", b);
    const Bytes message = bytesOf({1, 2, 3, 4, 5, 6, 7, 8});

    const auto exchange = [&] {
        for (int i = 0; i < 4; ++i) {
            toB->send(message);
            toA->send(message);
        }
        transport->pump();
    };
    exchange();
    exchange();   // the buffers have been through the queue and back

    EXPECT_EQ(allocation_counter::allocations_during(exchange), 0);
    EXPECT_EQ(a->bytes, 96u);
    EXPECT_EQ(b->bytes, 96u);
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
