// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// One connection, socket and counter set, even while audio is off or the game is loading.
#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

#include "common/joining_thread.h"
#include "datagram.h"

namespace openrac::voice {

// BIND proves the endpoint. A separate round trip proves that kind 2 can pass both ways.
class StatePath {
public:
    using Probe = std::array<std::uint8_t, 8>;

    void bind(std::uint64_t sequence, std::int64_t now);
    bool acknowledge(std::uint64_t sequence, std::int64_t now);
    // Whether the next probe may go: a late reply to the last one still has time to come.
    bool due(std::int64_t now) const;
    Probe probe(std::int64_t now);
    bool reply(Bytes body, std::int64_t now);
    bool bound(std::int64_t now) const;
    bool healthy(std::int64_t now) const;
    // A datagram from the server proves that it still knows this endpoint.
    void heard(std::int64_t now);
    // Whether it was healthy not long ago: a few lost probes do not mean that nothing passes.
    bool worked(std::int64_t now) const;

private:
    bool pending_ = false;
    std::uint64_t binding_ = 0;
    std::uint32_t probe_ = 0, echo_ = 0;
    unsigned unanswered_ = 0;
    std::int64_t round_trip_ = 0;
    std::int64_t sent_bind_ = 0, sent_probe_ = 0, bound_until_ = 0, healthy_until_ = 0;
};

// The socket reader never waits for a game tick. Retire the oldest sample on overflow.
template <std::size_t Capacity>
class Inbox {
public:
    void push(const Message& message, std::int64_t now);
    std::size_t pop(Buffer output, Kind& kind, std::int64_t now, std::int64_t lifetime);

    void clear() { first_ = size_ = dropped_ = 0; }

    void reject() { ++dropped_; }

    unsigned take_drops() { return std::exchange(dropped_, 0); }

private:
    struct Entry {
        Packet bytes;
        std::size_t length;
        std::int64_t at;
        Kind kind;
    };

    std::array<Entry, Capacity> entries_{};
    std::size_t first_ = 0, size_ = 0;
    unsigned dropped_ = 0;
};

template <std::size_t Capacity>
void Inbox<Capacity>::push(const Message& message, std::int64_t now) {
    if (size_ == Capacity) {
        first_ = (first_ + 1) % Capacity;
        --size_;
        ++dropped_;
    }
    auto& entry = entries_[(first_ + size_++) % Capacity];
    entry.at = now;
    entry.kind = message.kind;
    entry.length = message.body.size();
    std::ranges::copy(message.body, entry.bytes.begin());
}

template <std::size_t Capacity>
std::size_t Inbox<Capacity>::pop(
    Buffer output, Kind& kind, std::int64_t now, std::int64_t lifetime
) {
    while (size_) {
        const auto& entry = entries_[first_];
        first_ = (first_ + 1) % Capacity;
        --size_;
        if (entry.length > output.size() || now - entry.at >= lifetime) {
            ++dropped_;
            continue;
        }
        kind = entry.kind;
        std::copy_n(entry.bytes.begin(), entry.length, output.begin());
        return entry.length;
    }
    return 0;
}

// Only authenticated, unique packets reach this counter. A late arrival fills its gap.
struct SequenceTotals {
    std::array<std::uint64_t, 4> high{};
    std::uint64_t received = 0, expected = 0;

    void record(const Message& message) {
        auto& last = high[static_cast<std::size_t>(message.kind)];
        if (message.sequence > last) {
            const auto delta = message.sequence - last;
            if (delta > UINT64_MAX - expected) {
                return;
            }
            expected += delta;
            last = message.sequence;
        }
        if (received < expected) {
            ++received;
        }
    }
};

class Transport {
public:
    Transport() = default;
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    bool setup(const openrac_peer& peer, Bytes offer, std::uint32_t session);
    void close();

    bool voice() const { return voice_; }

    void listen(bool enabled);
    bool connected();
    unsigned network(std::uint64_t& received, std::uint64_t& expected);
    bool send(Kind kind, Bytes body);
    std::size_t speech(Buffer output, Kind& kind, unsigned& drops);
    std::size_t state(Buffer output, unsigned& drops);

private:
    void start();
    void stop();
    void run();
    bool write(Kind kind, Bytes body);
    void receive(const Message& message, std::int64_t now);

    openrac_peer peer_{};
    Datagram channel_;
    Socket socket_;
    bool voice_ = false, state_ = false;
    std::atomic<bool> running_{false}, listening_{false};
    std::mutex lock_;
    StatePath path_;
    SequenceTotals totals_;
    Inbox<256> movement_;
    Inbox<64> audio_;
    JoiningThread thread_;
};

}  // namespace openrac::voice
