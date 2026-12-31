// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_remote_transport.inl — implementation of dag_remote_transport.hpp declarations.
// Included at the bottom of dag_remote_transport.hpp; never include this file directly.

#pragma once

namespace dag::remote {

// ─────────────────────────────────────────────────────────────────────────────
// InProcessTransport
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<InProcessTransport> InProcessTransport::make(const Delivery delivery) {
    return std::shared_ptr<InProcessTransport>(new InProcessTransport(delivery));
}

inline ChannelPtr InProcessTransport::open(const std::string_view link, ChannelHandlerPtr handler) {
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

inline std::size_t InProcessTransport::pump() {
    std::unique_lock lock(mu_);
    return drain(lock);
}

inline void InProcessTransport::sever(const std::string_view link) {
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

inline void InProcessTransport::restore(const std::string_view link) {
    std::unique_lock lock(mu_);
    const std::size_t index = knownLink(link, "restore");
    Link& state = links_[index];
    if (state.severed) {
        state.severed = false;
        if (joined(state)) raise(index, Event::Kind::Up);
    }
    if (delivery_ == Delivery::Immediate) drain(lock);
}

inline void InProcessTransport::setCapacity(const std::size_t messages) {
    if (messages == 0) throw std::invalid_argument("InProcessTransport::setCapacity: at least 1");
    const std::lock_guard lock(mu_);
    capacity_ = messages;
}

inline std::size_t InProcessTransport::pendingCount() const {
    const std::lock_guard lock(mu_);
    return events_.size() - head_;
}

inline std::size_t InProcessTransport::linkIndex(const std::string_view name) {
    for (std::size_t i = 0; i < links_.size(); ++i)
        if (links_[i].name == name) return i;
    links_.push_back(Link{std::string(name), {}, false, 0});
    return links_.size() - 1;
}

inline std::size_t InProcessTransport::knownLink(const std::string_view name, const std::string_view call) const {
    for (std::size_t i = 0; i < links_.size(); ++i)
        if (links_[i].name == name) return i;
    throw std::invalid_argument(std::string("InProcessTransport::").append(call).append("('").append(name)
                                    .append("'): no end has opened this link"));
}

inline void InProcessTransport::push(const Event::Kind kind, const std::size_t link, const std::size_t side,
                                     Bytes bytes) {
    const Link& state = links_[link];
    events_.push_back(Event{kind, link, side, state.ends[side].id, state.joining, std::move(bytes)});
}

inline void InProcessTransport::raise(const std::size_t link, const Event::Kind kind) {
    push(kind, link, 0);
    push(kind, link, 1);
}

inline void InProcessTransport::part(const std::size_t link) {
    Link& state = links_[link];
    ++state.joining;
    for (std::size_t side = 0; side < 2; ++side) {
        state.ends[side].waiting = 0;
        state.ends[side].refused = false;
        if (state.ends[side].open) push(Event::Kind::Down, link, side);
    }
}

inline void InProcessTransport::shut(const std::size_t link, const std::size_t side) {
    Link& state = links_[link];
    const bool was = joined(state);
    state.ends[side] = End{};
    if (was) part(link);
}

inline void InProcessTransport::sweep() {
    for (std::size_t link = 0; link < links_.size(); ++link)
        for (std::size_t side = 0; side < 2; ++side) {
            const End& end = links_[link].ends[side];
            if (end.open && (end.handler.expired() || end.channel.expired())) shut(link, side);
        }
}

inline bool InProcessTransport::send(const std::size_t link, const std::size_t side, const std::uint64_t id,
                                     const ByteSpan message) {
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

inline void InProcessTransport::close(const std::size_t link, const std::size_t side, const std::uint64_t id) {
    std::unique_lock lock(mu_);
    const End& end = links_[link].ends[side];
    if (end.open && end.id == id) shut(link, side);
    if (delivery_ == Delivery::Immediate) drain(lock);
}

inline std::size_t InProcessTransport::drain(std::unique_lock<std::mutex>& lock) {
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

} // namespace dag::remote
