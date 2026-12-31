// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_remote_transport.hpp — what carries a link's bytes, and one that does it
// inside a process
//
// The contract
// ────────────
// A link between two engines is named by a string both configure. Each engine
// opens the name on its transport and gets a channel: its end of the link. The
// transport pairs the two ends that open one name, and tells each, through the
// handler it gave:
//
//   onUp        the two ends are joined. Messages may be sent.
//   onMessage   one message the other end sent, whole.
//   onWritable  a send() that was refused for want of room may be tried again.
//   onDown      the ends are no longer joined: the other end closed, its process
//               went, or the transport gave the link up. An onUp may follow.
//
// Between an onUp and the next onDown, the messages one end sends arrive at the
// other whole, in the order sent, none lost and none twice. What was in flight at
// an onDown may be lost. A transport promises nothing else: no shared memory, no
// shared clock, and whatever it does to authenticate a peer or to hide the bytes
// is its own business. How soon a silent peer becomes an onDown is the
// transport's to decide, and to configure.
//
// A transport calls a handler from one thread at a time, and never while that
// handler is still in an earlier call. It may call it before open() has
// returned, so every call that can answer is handed the channel: a handler does
// not wait for open()'s result. A handler should not throw: what a transport
// does with an exception is its own (InProcessTransport says below), and a
// transport with a thread of its own has nobody to hand one to.
//
// A transport holds a handler weakly. A handler that has been destroyed, or
// whose channel has, is an end that closed.
//
// send() never blocks. False means the message was not taken: the link is down
// (wait for onUp), or there is no room (wait for onWritable).
//
// Contents
// ────────
//  IChannelHandler     — what a transport tells an end
//  IChannel            — one end of a link: send() and close()
//  ITransport          — open(): a channel for a link name
//  InProcessTransport  — both ends in one process; a test pumps it by hand

#include "dag_remote_wire.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dag::remote {

class IChannel {
public:
    virtual ~IChannel() = default;

    /// Hand one message to the other end. Never blocks. False: not taken, because
    /// the link is down or there is no room; an onUp or an onWritable follows.
    virtual bool send(ByteSpan message) = 0;

    /// This end leaves the link. The other end is told onDown; this one is told
    /// nothing more.
    virtual void close() = 0;
};

using ChannelPtr = std::shared_ptr<IChannel>;

class IChannelHandler {
public:
    virtual ~IChannelHandler() = default;

    virtual void onUp(IChannel& channel) = 0;
    /// `message` is good only until the call returns.
    virtual void onMessage(IChannel& channel, ByteSpan message) = 0;
    virtual void onWritable(IChannel& channel) = 0;
    virtual void onDown() = 0;
};

using ChannelHandlerPtr = std::shared_ptr<IChannelHandler>;

class ITransport {
public:
    virtual ~ITransport() = default;

    /// This process's end of the link named `link`. The channel is down until the
    /// handler is told onUp. Keep the channel and the handler: the transport
    /// holds neither, and an end whose channel or handler is gone has closed.
    virtual ChannelPtr open(std::string_view link, ChannelHandlerPtr handler) = 0;
};

using TransportPtr = std::shared_ptr<ITransport>;

// ─────────────────────────────────────────────────────────────────────────────
// InProcessTransport — both ends of every link in one process.
//
// Everything a handler is told goes through one queue, in the order it happened,
// and is delivered by whichever thread drains the queue, one call at a time. A
// handler that sends from inside a call adds to the queue and is not called
// again until its call has returned.
//
//   Held       nothing is delivered until pump(). Two engines are driven from
//              one thread, a step at a time, with no thread and no clock:
//                  a.step(); transport->pump(); b.step();
//   Immediate  every send(), open(), close(), sever() and restore() drains the
//              queue before it returns, on the caller's thread, unless a drain is
//              already under way, which then delivers what the caller added. For
//              two engines that run() on two threads of one process.
//
// sever() is a link that fails with both processes alive: both ends are told
// onDown, and what was sent and not yet delivered is lost. restore() joins them
// again. setCapacity() bounds the messages waiting for each end, so that a test
// can hold a sender at "no room".
//
// An exception from a handler leaves through the call that was draining: pump(),
// or in Immediate the send() or other call that drained. The call it was thrown
// from counts as made, and the rest of the queue waits for the next drain.
//
// A drain allocates nothing once warm: a message is copied into a buffer the
// transport keeps and takes back.
// ─────────────────────────────────────────────────────────────────────────────
class InProcessTransport final
    : public ITransport
    , public std::enable_shared_from_this<InProcessTransport>
{
public:
    enum class Delivery : std::uint8_t { Held, Immediate };

    static std::shared_ptr<InProcessTransport> make(const Delivery delivery = Delivery::Held) {
        return std::shared_ptr<InProcessTransport>(new InProcessTransport(delivery));
    }

    /// Throws std::logic_error when both ends of `link` are already open.
    ChannelPtr open(const std::string_view link, ChannelHandlerPtr handler) override {
        if (!handler) throw std::invalid_argument("InProcessTransport::open('" + std::string(link) + "'): null handler");
        std::unique_lock lock(mu_);
        sweep();
        const std::size_t index = linkIndex(link);
        Link& state = links_[index];
        const std::size_t side = !state.ends[0].open ? 0 : 1;
        if (state.ends[side].open)
            throw std::logic_error("InProcessTransport::open('" + std::string(link) + "'): both ends are already open");
        auto channel = std::make_shared<Channel>(shared_from_this(), index, side, ++lastEndId_);
        state.ends[side] = End{handler, channel, lastEndId_, true, false, 0, false};
        if (joined(state)) raise(index, Event::Kind::Up);
        if (delivery_ == Delivery::Immediate) drain(lock);
        return channel;
    }

    /// Deliver everything queued, and whatever the handlers queue meanwhile.
    /// Returns the calls made to handlers. 0 when another thread is draining.
    std::size_t pump() {
        std::unique_lock lock(mu_);
        return drain(lock);
    }

    /// The link fails: both ends are told onDown, and messages not yet delivered
    /// are lost. Throws std::invalid_argument for a name nobody has opened.
    void sever(const std::string_view link) {
        std::unique_lock lock(mu_);
        const std::size_t index = knownLink(link, "sever");
        Link& state = links_[index];
        if (!state.severed) {
            const bool was = joined(state);
            state.severed = true;
            if (was) part(index);
        }
        if (delivery_ == Delivery::Immediate) drain(lock);
    }

    /// The link works again: if both ends are open they are told onUp.
    void restore(const std::string_view link) {
        std::unique_lock lock(mu_);
        const std::size_t index = knownLink(link, "restore");
        Link& state = links_[index];
        if (state.severed) {
            state.severed = false;
            if (joined(state)) raise(index, Event::Kind::Up);
        }
        if (delivery_ == Delivery::Immediate) drain(lock);
    }

    /// The most messages that may wait for one end. A send() beyond it is
    /// refused, and the sender is told onWritable once one has been delivered.
    /// Throws std::invalid_argument for 0. Unbounded until this is called.
    void setCapacity(const std::size_t messages) {
        if (messages == 0) throw std::invalid_argument("InProcessTransport::setCapacity: at least 1");
        const std::lock_guard lock(mu_);
        capacity_ = messages;
    }

    /// Calls to handlers that are queued and not yet made.
    std::size_t pendingCount() const {
        const std::lock_guard lock(mu_);
        return events_.size() - head_;
    }

private:
    explicit InProcessTransport(const Delivery delivery) : delivery_(delivery) {}

    class Channel final : public IChannel {
    public:
        Channel(std::shared_ptr<InProcessTransport> transport, const std::size_t link, const std::size_t side,
                const std::uint64_t id)
            : transport_(std::move(transport)), link_(link), side_(side), id_(id) {}

        bool send(const ByteSpan message) override { return transport_->send(link_, side_, id_, message); }
        void close() override { transport_->close(link_, side_, id_); }

    private:
        std::shared_ptr<InProcessTransport> transport_;
        std::size_t link_;
        std::size_t side_;
        std::uint64_t id_;   // tells this channel from a later one that took the same side
    };

    struct End {
        std::weak_ptr<IChannelHandler> handler;
        std::weak_ptr<Channel> channel;
        std::uint64_t id = 0;
        bool open = false;
        bool up = false;           // told onUp, and not onDown since
        std::size_t waiting = 0;   // messages queued for this end, in this joining
        bool refused = false;      // this end had a send() refused for want of room
    };

    struct Link {
        std::string name;
        std::array<End, 2> ends;
        bool severed = false;
        std::uint64_t joining = 0;   // counts partings: a message of an earlier joining is lost
    };

    struct Event {
        enum class Kind : std::uint8_t { Up, Message, Writable, Down };
        Kind kind = Kind::Up;
        std::size_t link = 0;
        std::size_t side = 0;
        std::uint64_t endId = 0;
        std::uint64_t joining = 0;
        Bytes bytes;
    };

    static bool joined(const Link& state) { return state.ends[0].open && state.ends[1].open && !state.severed; }

    std::size_t linkIndex(const std::string_view name) {
        for (std::size_t i = 0; i < links_.size(); ++i)
            if (links_[i].name == name) return i;
        links_.push_back(Link{std::string(name), {}, false, 0});
        return links_.size() - 1;
    }

    std::size_t knownLink(const std::string_view name, const std::string_view call) const {
        for (std::size_t i = 0; i < links_.size(); ++i)
            if (links_[i].name == name) return i;
        throw std::invalid_argument(std::string("InProcessTransport::").append(call).append("('").append(name)
                                        .append("'): no end has opened this link"));
    }

    void push(const Event::Kind kind, const std::size_t link, const std::size_t side, Bytes bytes = {}) {
        const Link& state = links_[link];
        events_.push_back(Event{kind, link, side, state.ends[side].id, state.joining, std::move(bytes)});
    }

    /// Tell both ends of a link, which must both be open.
    void raise(const std::size_t link, const Event::Kind kind) {
        push(kind, link, 0);
        push(kind, link, 1);
    }

    /// The link stops being joined: what is in flight is lost, and each end still
    /// open is told.
    void part(const std::size_t link) {
        Link& state = links_[link];
        ++state.joining;
        for (std::size_t side = 0; side < 2; ++side) {
            state.ends[side].waiting = 0;
            state.ends[side].refused = false;
            if (state.ends[side].open) push(Event::Kind::Down, link, side);
        }
    }

    void shut(const std::size_t link, const std::size_t side) {
        Link& state = links_[link];
        const bool was = joined(state);
        state.ends[side] = End{};
        if (was) part(link);
    }

    /// An end whose handler or channel has been destroyed has closed.
    void sweep() {
        for (std::size_t link = 0; link < links_.size(); ++link)
            for (std::size_t side = 0; side < 2; ++side) {
                const End& end = links_[link].ends[side];
                if (end.open && (end.handler.expired() || end.channel.expired())) shut(link, side);
            }
    }

    bool send(const std::size_t link, const std::size_t side, const std::uint64_t id, const ByteSpan message) {
        std::unique_lock lock(mu_);
        Link& state = links_[link];
        End& from = state.ends[side];
        End& to = state.ends[1 - side];
        if (!from.open || from.id != id || !joined(state)) return false;
        if (to.waiting >= capacity_) {
            from.refused = true;
            return false;
        }
        Bytes bytes;
        if (!spare_.empty()) {
            bytes = std::move(spare_.back());
            spare_.pop_back();
        }
        bytes.assign(message.begin(), message.end());
        ++to.waiting;
        push(Event::Kind::Message, link, 1 - side, std::move(bytes));
        if (delivery_ == Delivery::Immediate) drain(lock);
        return true;
    }

    void close(const std::size_t link, const std::size_t side, const std::uint64_t id) {
        std::unique_lock lock(mu_);
        const End& end = links_[link].ends[side];
        if (end.open && end.id == id) shut(link, side);
        if (delivery_ == Delivery::Immediate) drain(lock);
    }

    std::size_t drain(std::unique_lock<std::mutex>& lock) {
        if (draining_) return 0;
        draining_ = true;
        std::size_t calls = 0;
        for (;;) {
            sweep();
            if (head_ == events_.size()) break;
            Event event = std::move(events_[head_++]);
            if (head_ == events_.size()) {
                events_.clear();
                head_ = 0;
            }
            // What the event still means, decided under the lock. A message or a
            // Writable is lost with the joining it belongs to. An Up stands for the
            // joining it was raised for, while that lasts. A Down is told to an end
            // that was told Up, so every end hears them in pairs.
            ChannelHandlerPtr handler;
            std::shared_ptr<Channel> channel;
            {
                Link& state = links_[event.link];
                End& end = state.ends[event.side];
                const bool current = event.joining == state.joining;
                bool stands = end.open && end.id == event.endId;
                switch (event.kind) {
                    case Event::Kind::Up:       stands = stands && current && joined(state) && !end.up; break;
                    case Event::Kind::Message:
                    case Event::Kind::Writable: stands = stands && current && end.up; break;
                    case Event::Kind::Down:     stands = stands && end.up; break;
                }
                if (stands) {
                    handler = end.handler.lock();
                    channel = end.channel.lock();
                }
                if (handler && channel) {
                    if (event.kind == Event::Kind::Up) end.up = true;
                    if (event.kind == Event::Kind::Down) end.up = false;
                    if (event.kind == Event::Kind::Message) {
                        --end.waiting;
                        End& sender = state.ends[1 - event.side];
                        if (sender.refused) {
                            sender.refused = false;
                            push(Event::Kind::Writable, event.link, 1 - event.side);
                        }
                    }
                }
            }
            // Called, and let go of, outside the lock: a handler may send, and the
            // last reference to one may be this one.
            lock.unlock();
            try {
                if (handler && channel) {
                    ++calls;
                    switch (event.kind) {
                        case Event::Kind::Up:       handler->onUp(*channel); break;
                        case Event::Kind::Message:  handler->onMessage(*channel, event.bytes); break;
                        case Event::Kind::Writable: handler->onWritable(*channel); break;
                        case Event::Kind::Down:     handler->onDown(); break;
                    }
                }
            } catch (...) {
                handler.reset();
                channel.reset();
                lock.lock();
                draining_ = false;
                throw;
            }
            handler.reset();
            channel.reset();
            lock.lock();
            if (event.bytes.capacity() != 0) spare_.push_back(std::move(event.bytes));
        }
        draining_ = false;
        return calls;
    }

    const Delivery delivery_;
    mutable std::mutex mu_;
    std::vector<Link> links_;          // an index is a link's for the life of the transport
    std::vector<Event> events_;        // the queue: events_[head_] is next
    std::size_t head_ = 0;
    std::vector<Bytes> spare_;         // message buffers, kept for their capacity
    std::size_t capacity_ = std::numeric_limits<std::size_t>::max();
    std::uint64_t lastEndId_ = 0;
    bool draining_ = false;
};

} // namespace dag::remote
